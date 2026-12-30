// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/library.h"
#include "engine/path_text.h"

#include "engine/loudness.h"
#include "engine/numbers.h"

#include <filesystem>
#include <system_error>
#include <algorithm>
#include <unordered_map>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <set>

#include "library/file_signature.h"
#include "library/guess.h"
#include "library/text.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

// The library file as its first version had it. A new file is made as this and then brought up
// to date by the same steps as an old one (kUpgrades below), so that the two cannot drift apart.
// Never change this text: add a step.
const char* const kSchema = R"sql(
CREATE TABLE roots (
	id INTEGER PRIMARY KEY,
	path TEXT NOT NULL UNIQUE,
	added INTEGER NOT NULL,
	last_scan INTEGER
);
CREATE TABLE files (
	id INTEGER PRIMARY KEY,
	root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
	path TEXT NOT NULL,                -- inside the root, with "/" between folders
	folder TEXT NOT NULL,              -- the path without the file's name; "" for the root itself
	name TEXT NOT NULL,
	size INTEGER NOT NULL,
	mtime INTEGER NOT NULL,
	added INTEGER NOT NULL,
	missing_since INTEGER,
	problem TEXT,
	has_picture INTEGER NOT NULL DEFAULT 0,
	fingerprint TEXT,
	UNIQUE (root, path)
);
CREATE INDEX files_folder ON files (root, folder);
CREATE TABLE albums (
	id INTEGER PRIMARY KEY,
	key TEXT NOT NULL UNIQUE,
	place TEXT NOT NULL,               -- folder and folded title: what albums that may be one album share
	names_artist INTEGER NOT NULL,     -- its tracks say who the album is by
	title TEXT NOT NULL,
	sort TEXT NOT NULL,
	artist TEXT,
	artist_sort TEXT,
	search TEXT,
	date TEXT,
	original_date TEXT,
	year INTEGER NOT NULL DEFAULT 0,
	label TEXT,
	catalog_number TEXT,
	compilation INTEGER NOT NULL DEFAULT 0,
	discs INTEGER NOT NULL DEFAULT 0,
	tracks INTEGER NOT NULL DEFAULT 0,
	seconds REAL NOT NULL DEFAULT 0,
	format TEXT,
	channels INTEGER NOT NULL DEFAULT 0,
	cover TEXT,                        -- full path of an image file, or of an audio file with a picture inside
	cover_embedded INTEGER NOT NULL DEFAULT 0,
	added INTEGER NOT NULL
);
CREATE TABLE folder_images (
	root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
	folder TEXT NOT NULL,
	name TEXT NOT NULL,
	size INTEGER NOT NULL
);
CREATE INDEX folder_images_folder ON folder_images (root, folder);
CREATE TABLE tracks (
	id INTEGER PRIMARY KEY,
	file INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,
	subtrack INTEGER NOT NULL DEFAULT -1,
	area INTEGER NOT NULL DEFAULT 0,
	alternate INTEGER NOT NULL DEFAULT 0,
	present INTEGER NOT NULL DEFAULT 1,
	part_from REAL NOT NULL DEFAULT 0,  -- a part of the file only, in seconds (cue sheets); part_to 0: to its end
	part_to REAL NOT NULL DEFAULT 0,
	album INTEGER REFERENCES albums(id) ON DELETE SET NULL,
	title TEXT NOT NULL,
	sort TEXT NOT NULL,
	subtitle TEXT,
	artist TEXT,
	artist_sort TEXT,
	guessed INTEGER NOT NULL DEFAULT 0,  -- which of these were read from the file's name and folder (GuessedField)
	-- what the track says about its album; the album's own row is put together from these
	album_title TEXT,
	album_sort TEXT,
	album_artist TEXT,
	album_artist_sort TEXT,
	mb_album_id TEXT,
	mb_release_group_id TEXT,
	label TEXT,
	catalog_number TEXT,
	compilation INTEGER NOT NULL DEFAULT 0,
	disc INTEGER NOT NULL DEFAULT 0,
	disc_total INTEGER NOT NULL DEFAULT 0,
	disc_subtitle TEXT,
	track INTEGER NOT NULL DEFAULT 0,
	track_total INTEGER NOT NULL DEFAULT 0,
	date TEXT,
	original_date TEXT,
	year INTEGER NOT NULL DEFAULT 0,
	work TEXT,
	movement TEXT,
	movement_number INTEGER NOT NULL DEFAULT 0,
	movement_total INTEGER NOT NULL DEFAULT 0,
	comment TEXT,
	lyrics TEXT,
	isrc TEXT,
	mb_recording_id TEXT,
	mb_track_id TEXT,
	seconds REAL NOT NULL DEFAULT 0,
	format TEXT,
	rate INTEGER NOT NULL DEFAULT 0,
	channels INTEGER NOT NULL DEFAULT 0,
	bits INTEGER NOT NULL DEFAULT 0,
	kbps INTEGER NOT NULL DEFAULT 0,
	lossless INTEGER NOT NULL DEFAULT 0,
	track_gain REAL,
	track_peak REAL,
	album_gain REAL,
	album_peak REAL,
	rating INTEGER,
	play_count INTEGER NOT NULL DEFAULT 0,
	skip_count INTEGER NOT NULL DEFAULT 0,
	last_played INTEGER,
	added INTEGER NOT NULL,
	UNIQUE (file, subtrack, area)
);
CREATE INDEX tracks_album ON tracks (album);
CREATE INDEX albums_place ON albums (place);
CREATE TABLE people (
	id INTEGER PRIMARY KEY,
	key TEXT NOT NULL UNIQUE,
	name TEXT NOT NULL,
	sort TEXT NOT NULL
);
CREATE TABLE credits (
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	person INTEGER NOT NULL REFERENCES people(id) ON DELETE CASCADE,
	role INTEGER NOT NULL,
	part TEXT,
	position INTEGER NOT NULL
);
CREATE INDEX credits_track ON credits (track);
CREATE INDEX credits_person ON credits (person, role);
CREATE TABLE genres (
	id INTEGER PRIMARY KEY,
	key TEXT NOT NULL UNIQUE,
	name TEXT NOT NULL
);
CREATE TABLE track_genres (
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	genre INTEGER NOT NULL REFERENCES genres(id) ON DELETE CASCADE,
	position INTEGER NOT NULL
);
CREATE INDEX track_genres_track ON track_genres (track);
CREATE INDEX track_genres_genre ON track_genres (genre);
CREATE TABLE track_tags (
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	key TEXT NOT NULL,
	value TEXT NOT NULL
);
CREATE INDEX track_tags_track ON track_tags (track);
-- The words to search by, folded (see text.h), so the plain tokenizer is all that is needed.
CREATE VIRTUAL TABLE track_search USING fts5(title, artist, album, composer, genre, more, tokenize = 'unicode61', prefix = '1 2 3');
CREATE TRIGGER track_gone AFTER DELETE ON tracks BEGIN
	DELETE FROM track_search WHERE rowid = old.id;
END;
)sql";

// From one version of the library file to the next. Each step is run once, in order, inside the
// transaction that also writes the new version number.
struct Upgrade {
	int to;
	const char* sql;
};
constexpr Upgrade kUpgrades[] = {
	// 2: playlists. An entry points at a track of the library and also notes what it is (the
	// file, which part of it, what it is called): a track the library loses stays in the playlist
	// as what it was, and is found again by that when the file comes back.
	{2, R"sql(
CREATE TABLE playlists (
	id INTEGER PRIMARY KEY,
	name TEXT NOT NULL,
	folded TEXT NOT NULL,
	created INTEGER NOT NULL,
	changed INTEGER NOT NULL
);
CREATE TABLE playlist_items (
	id INTEGER PRIMARY KEY,
	playlist INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,
	position INTEGER NOT NULL,
	track INTEGER REFERENCES tracks(id) ON DELETE SET NULL,
	path TEXT NOT NULL,                -- the file, as a full path
	subtrack INTEGER NOT NULL DEFAULT -1,
	area INTEGER NOT NULL DEFAULT 0,
	part_from REAL NOT NULL DEFAULT 0,
	part_to REAL NOT NULL DEFAULT 0,
	title TEXT,
	artist TEXT,
	album TEXT,
	seconds REAL NOT NULL DEFAULT 0
);
CREATE INDEX playlist_items_order ON playlist_items (playlist, position);
CREATE INDEX playlist_items_track ON playlist_items (track);
-- A track that leaves the library leaves its names with the entries that pointed at it.
CREATE TRIGGER playlist_track_gone BEFORE DELETE ON tracks BEGIN
	UPDATE playlist_items SET title = old.title, artist = COALESCE(old.artist, old.album_artist), album = old.album_title, seconds = old.seconds,
		subtrack = old.subtrack, area = old.area, part_from = old.part_from, part_to = old.part_to
	WHERE track = old.id;
END;
)sql"},
	// 3: the loudness Arietta measured itself. A track's own, and that of the album it was measured
	// with (the same number in all of the album's tracks), with how many tracks that album had then
	// and how long the track was: a track whose length is another now, or an album that has gained
	// or lost a track, is measured anew.
	{3, R"sql(
ALTER TABLE tracks ADD COLUMN measured_lufs REAL;
ALTER TABLE tracks ADD COLUMN measured_peak REAL;
ALTER TABLE tracks ADD COLUMN measured_seconds REAL;
ALTER TABLE tracks ADD COLUMN measured_album_lufs REAL;
ALTER TABLE tracks ADD COLUMN measured_album_peak REAL;
ALTER TABLE tracks ADD COLUMN measured_album_tracks INTEGER;
)sql"},
	// 4: playlists that keep themselves. Such a playlist has a rule (query.h) and no entries of
	// its own: what it holds is what the rule finds when it is asked.
	{4, R"sql(
ALTER TABLE playlists ADD COLUMN rule TEXT;
)sql"},
	// 5: corrections. What the listener says a track is called, field by field, over what its
	// file says. They go when the track's row goes, like its rating.
	{5, R"sql(
CREATE TABLE track_edits (
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	field TEXT NOT NULL,
	value TEXT NOT NULL,
	PRIMARY KEY (track, field)
) WITHOUT ROWID;
)sql"},
	// 6: what was listened to (listening.cpp). A row for each time something stopped being
	// heard: when, which track, for how long; and what the track was called then, for when it
	// is no longer in the library, and for music that never was. What had been played before
	// there was such a record is known only as a count and a last time: of each such track
	// one listen is noted at that time, of the length that is certain (half of it, or four
	// minutes, which is what made it count).
	{6, R"sql(
CREATE TABLE listens (
	id INTEGER PRIMARY KEY,
	at INTEGER NOT NULL,               -- when it ended, seconds since 1970
	track INTEGER REFERENCES tracks(id) ON DELETE SET NULL,
	seconds REAL NOT NULL,             -- how long it was heard
	counted INTEGER NOT NULL DEFAULT 0, -- a play: to its end, half of it, or four minutes
	title TEXT,
	artist TEXT,
	album TEXT,
	album_artist TEXT,
	length REAL NOT NULL DEFAULT 0,
	format TEXT,
	dsd INTEGER NOT NULL DEFAULT 0,
	lossless INTEGER NOT NULL DEFAULT 0,
	zone INTEGER NOT NULL DEFAULT 0    -- how far the listener's clock was ahead of the time above then, in seconds
);
-- What is asked about a stretch of time is answered from this alone, without the rows.
CREATE INDEX listens_when ON listens (at, track, seconds, counted, zone, dsd, lossless);
CREATE INDEX listens_track ON listens (track);
INSERT INTO listens (at, track, seconds, counted, title, artist, album, album_artist, length, format, dsd, lossless, zone)
SELECT last_played, id, min(seconds / 2, 240), 1, title, artist, album_title, album_artist, seconds, format, bits = 1, lossless,
       CAST(strftime('%s', last_played, 'unixepoch', 'localtime') AS INTEGER) - last_played
FROM tracks WHERE play_count > 0 AND last_played IS NOT NULL AND last_played > 0;
)sql"},
	// 7: an artist taken from a file's name ("006 - The Doors - Light My Fire") is no longer the
	// album's artist as well, which made an album of every artist in a folder of untagged files
	// (guess.h). The files whose album and artist were both guessed are read again at the next scan.
	{7, R"sql(
UPDATE files SET mtime = -1 WHERE id IN (SELECT file FROM tracks WHERE (guessed & 6) = 6);
)sql"},
	// 8: stations of internet radio the listener keeps (stations.cpp, radio.h): an address and
	// the name it is known by, where it came from (a directory's own id for it), how often and
	// when it was last listened to.
	{8, R"sql(
CREATE TABLE stations (
	id INTEGER PRIMARY KEY,
	name TEXT NOT NULL,
	url TEXT NOT NULL,
	homepage TEXT,
	genre TEXT,
	country TEXT,
	source TEXT,                       -- "radio-browser:<its id>" for one found in that directory
	added INTEGER NOT NULL,
	last_played INTEGER,
	play_count INTEGER NOT NULL DEFAULT 0,
	position INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX stations_url ON stations (url);
)sql"},
	// 9: what waits to be sent to a service on the network the listener has asked for (what was
	// listened to, for ListenBrainz: listenbrainz.h in the app), kept until the service took it.
	{9, R"sql(
CREATE TABLE outbox (
	id INTEGER PRIMARY KEY,
	service TEXT NOT NULL,
	at INTEGER NOT NULL,               -- when it happened (Unix time)
	body TEXT NOT NULL                 -- what is sent, as the service takes it
);
CREATE INDEX outbox_service ON outbox (service, id);
)sql"},
	// 10: what was taken in from another player, per track: its counts as they were at the last
	// import, so that taking in the same record again adds only what was played there since.
	{10, R"sql(
CREATE TABLE imported (
	source TEXT NOT NULL,              -- the kind of player: "strawberry", "itunes"
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	plays INTEGER NOT NULL DEFAULT 0,
	skips INTEGER NOT NULL DEFAULT 0,
	PRIMARY KEY (source, track)
);
CREATE INDEX imported_track ON imported (track);
-- What the file said of its rating at the last reading (0: nothing; NULL: not read since this
-- version), so that a rating written into it by another program is taken, and the listener's
-- own here is not undone by a file that says what it said before.
ALTER TABLE tracks ADD COLUMN file_rating INTEGER;
)sql"},
	// 11: a file names its own parts in more ways than a cue sheet in its tags: FLAC's cue sheet
	// block, and chapters (cue.h). The files that may do so and are one track of nine minutes
	// or more are read again at the next scan.
	{11, R"sql(
UPDATE files SET mtime = -1 WHERE id IN (SELECT file FROM tracks GROUP BY file HAVING COUNT(*) = 1 AND MAX(seconds) >= 540 AND MAX(part_from) = 0 AND MAX(part_to) = 0)
	AND (path LIKE '%.flac' OR path LIKE '%.m4a' OR path LIKE '%.m4b' OR path LIKE '%.mka' OR path LIKE '%.ogg' OR path LIKE '%.oga'
	     OR path LIKE '%.opus' OR path LIKE '%.mp3' OR path LIKE '%.wv' OR path LIKE '%.tak' OR path LIKE '%.ape' OR path LIKE '%.tta');
)sql"},
	// 12: where a long track was left, for it to go on from there when the listener starts it by
	// itself again (going_on_from).
	{12, R"sql(
CREATE TABLE left_off (
	track INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
	seconds REAL NOT NULL,             -- where it was left
	at INTEGER NOT NULL                -- when (seconds since 1970)
);
)sql"},
	// 13: in the search index every letter of a script written without spaces (Chinese, Japanese,
	// Thai ...) stands apart, so that a search finds it inside a run of such letters
	// (search_words, text.h). Only the rows that hold such letters change.
	{13, R"sql(
UPDATE track_search SET title = search_words(title), artist = search_words(artist), album = search_words(album), composer = search_words(composer),
	genre = search_words(genre), more = search_words(more)
	WHERE search_words(title || ' ' || artist || ' ' || album || ' ' || composer || ' ' || genre || ' ' || more) <> title || ' ' || artist || ' ' || album || ' ' || composer || ' ' || genre || ' ' || more;
)sql"},
	// 14: playlists found in the music folders (M3U, PLS and XSPF files), shown by themselves: a
	// row of playlists whose entries the scanner keeps as the file says (keep_found_playlists).
	{14, R"sql(
ALTER TABLE playlists ADD COLUMN found_root INTEGER REFERENCES roots(id) ON DELETE CASCADE;   -- the library folder it lies in
ALTER TABLE playlists ADD COLUMN found_path TEXT;                                             -- inside that folder
ALTER TABLE playlists ADD COLUMN found_mark INTEGER;                                          -- the file's size and time, as one number
CREATE UNIQUE INDEX playlists_found ON playlists (found_root, found_path);
-- The files of those kinds that are no playlist to show (an album's list, one that names nothing
-- Arietta plays), so that they are not read at every scan.
CREATE TABLE passed_lists (
	root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
	path TEXT NOT NULL,
	mark INTEGER NOT NULL,
	PRIMARY KEY (root, path)
);
)sql"},
	// 15: writers named in one value with commas between them are taken apart where each part is
	// a whole name (writers_apart, tags.h). The files of tracks credited to a composer or a
	// lyricist with a comma in the name are read again at the next scan.
	{15, R"sql(
UPDATE files SET mtime = -1 WHERE id IN (SELECT t.file FROM tracks t JOIN credits c ON c.track = t.id JOIN people p ON p.id = c.person
	WHERE c.role IN (3, 5) AND p.name LIKE '%,%');
)sql"},
	// 16: an album's picture carries a mark of the file it is read from (its size and time), so
	// that a picture replaced under the same name is another picture to the views, which keep
	// pictures by their addresses. The next scan notes the pictures' times and the marks.
	{16, R"sql(
ALTER TABLE folder_images ADD COLUMN mtime INTEGER NOT NULL DEFAULT 0;
ALTER TABLE albums ADD COLUMN cover_mark INTEGER NOT NULL DEFAULT 0;
)sql"},
	// 17: which meter made a measurement (kLoudnessMeter). Those of before, 0, are measured again by
	// themselves: until 2026-12-11 the meter looked for true peaks only where the newest sample was
	// high and never at a piece's last samples, so its peaks read low (loud masters by 0.34 dB on
	// average). Their numbers are used meanwhile.
	{17, R"sql(
ALTER TABLE tracks ADD COLUMN measured_by INTEGER NOT NULL DEFAULT 0;
)sql"},
	// 18: what a file's bytes are (file_signature.h), noted when it is read, so that the scanner
	// can tell a file moved from another of the same size and time. Files read before have none
	// until they are read again: the scanner treats them as before for files without tags.
	{18, R"sql(
ALTER TABLE files ADD COLUMN signature TEXT;
)sql"},
	// 19: editions of one album grouped by the listener, by their tracks (editions.cpp); the
	// documents beside the music (booklets), noted by the scan as pictures are; and the release
	// groups of the files, looked up when an album's page asks for other editions of it.
	{19, R"sql(
CREATE TABLE editions (
	track INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
	family INTEGER NOT NULL,
	preferred INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX editions_family ON editions (family);
CREATE TABLE folder_documents (
	root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
	folder TEXT NOT NULL,
	name TEXT NOT NULL,
	size INTEGER NOT NULL,
	mtime INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX folder_documents_folder ON folder_documents (root, folder);
CREATE INDEX tracks_release_group ON tracks (mb_release_group_id) WHERE mb_release_group_id IS NOT NULL;
)sql"},
	// 20: the listener's own notes (notes.cpp), on a track (about 0) or on its album (about 1). An
	// album's note is kept with each of its tracks, as a picture of a lookup is, since an album
	// renamed is another row: the note goes where the tracks go, and with them when they leave.
	{20, R"sql(
CREATE TABLE notes (
	track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
	about INTEGER NOT NULL,
	text TEXT NOT NULL,
	changed INTEGER NOT NULL,
	PRIMARY KEY (track, about)
) WITHOUT ROWID;
)sql"},
	// 21: what a listener cannot make again stays through what a scan meets half way.
	// - `aside`: the track's file is there and does not hold it now (its cue sheet is away), or could
	//   not be read. Such a row is out of sight and is the track again when the file holds it again.
	// - The albums a change touched, until they are put together anew (finish_changes): kept only in
	//   memory, those of a scan that was ended part way stayed as they were for good. Every album is
	//   put together once now, which mends the libraries that has happened to.
	// - The highest number each kind of row ever had, so that none is given out again: queues, state
	//   files and the converter's records name tracks, albums and playlists by their numbers.
	// - `came`: which scan took a file in, counted by those that got to their end (0: one from before
	//   this). A copy that came by a later scan than its original can be where that went; two that
	//   came together are two.
	// - `again`: to be read at the next scan whatever its size and time say, which stay as they are, since a
	//   file is also known by them where it moved. Once for the files noted as unreadable so far: a disk
	//   or share that went while it was read left all its files so, with their right sizes and times.
	//   And for those whose names are of where they lay before (put_names_right).
	{21, R"sql(
ALTER TABLE tracks ADD COLUMN aside INTEGER NOT NULL DEFAULT 0;
UPDATE tracks SET aside = 1 WHERE present = 0 AND file IN (SELECT id FROM files WHERE missing_since IS NULL);
CREATE TABLE albums_due (album INTEGER PRIMARY KEY);
INSERT INTO albums_due SELECT id FROM albums;
CREATE TABLE numbers (kind TEXT PRIMARY KEY, given INTEGER NOT NULL) WITHOUT ROWID;
INSERT INTO numbers SELECT 'track', COALESCE(MAX(id), 0) FROM tracks;
INSERT INTO numbers SELECT 'album', COALESCE(MAX(id), 0) FROM albums;
INSERT INTO numbers SELECT 'playlist', COALESCE(MAX(id), 0) FROM playlists;
ALTER TABLE files ADD COLUMN came INTEGER NOT NULL DEFAULT 0;
ALTER TABLE files ADD COLUMN again INTEGER NOT NULL DEFAULT 0;
UPDATE files SET again = 1 WHERE problem IS NOT NULL;
INSERT INTO numbers VALUES ('scan', 0);
CREATE TRIGGER track_number_kept AFTER DELETE ON tracks BEGIN
	UPDATE numbers SET given = old.id WHERE kind = 'track' AND given < old.id;
END;
CREATE TRIGGER album_number_kept AFTER DELETE ON albums BEGIN
	UPDATE numbers SET given = old.id WHERE kind = 'album' AND given < old.id;
END;
CREATE TRIGGER playlist_number_kept AFTER DELETE ON playlists BEGIN
	UPDATE numbers SET given = old.id WHERE kind = 'playlist' AND given < old.id;
END;
)sql"},
};

constexpr int kSchemaVersion = std::end(kUpgrades)[-1].to;

// The folded name of the one entry for albums of many artists.
constexpr std::string_view kManyArtists = "various artists";
// What a row of track_tags begins with that is Arietta's own and no field of the file.
constexpr char kOwnTag = '\x1f';

// The columns of a TrackRow, for every query that returns tracks.
const char* const kTrackSelect =
	"SELECT t.id, COALESCE(t.album, 0), r.path, f.path, t.subtrack, t.area, t.alternate, t.title, t.artist, t.album_title, t.album_artist,"
	" t.disc, t.track, t.disc_subtitle, t.work, t.movement, t.movement_number, t.date, t.seconds, t.format, t.rate, t.channels, t.bits, t.kbps,"
	" t.lossless, COALESCE(t.rating, 0), t.play_count, t.skip_count, COALESCE(t.last_played, 0), t.added, t.guessed, t.part_from, t.part_to, t.present,"
	" t.track_gain, t.track_peak, t.album_gain, t.album_peak, t.measured_lufs, t.measured_peak, t.measured_seconds, t.measured_album_lufs, t.measured_album_peak,"
	" (SELECT n.text FROM notes n WHERE n.track = t.id AND n.about = 0)"
	" FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root ";

const char* const kAlbumSelect =
	"SELECT a.id, a.title, a.artist, a.date, a.original_date, a.year, a.tracks, a.discs, a.seconds, a.format, a.channels, a.compilation,"
	" a.label, a.catalog_number, a.added, a.cover, a.cover_embedded, a.cover_mark FROM albums a ";

AlbumRow album_row(Statement& s) {
	AlbumRow a;
	a.id = s.integer(0);
	a.title = s.text(1);
	a.artist = s.text(2);
	a.date = s.text(3);
	a.original_date = s.text(4);
	a.year = (int)s.integer(5);
	a.tracks = (int)s.integer(6);
	a.discs = (int)s.integer(7);
	a.seconds = s.real(8);
	a.format = s.text(9);
	a.channels = (int)s.integer(10);
	a.compilation = s.integer(11) != 0;
	a.label = s.text(12);
	a.catalog_number = s.text(13);
	a.added = s.integer(14);
	a.cover = s.text(15);
	a.cover_embedded = s.integer(16) != 0;
	a.cover_mark = s.integer(17);
	return a;
}

std::string lower_ascii(std::string s) {
	for (char& c : s)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return s;
}

bool is_word_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (unsigned char)c >= 0x80; }
bool is_separator(char c) { return c == ' ' || c == '-' || c == '_' || c == ',' || c == ':' || c == '.'; }

// The words that say which disc of a set something is: "cd1", "disc 2", "disk-03", "disc 1 of 2".
// `low` is the text in small letters; true if such words begin at `at`, and then where they end
// and the disc's number.
bool disc_words_at(const std::string& low, size_t at, size_t& end, int& number) {
	if (at > 0 && is_word_char(low[at - 1])) return false;
	size_t pos = std::string::npos;
	for (const char* name : {"sacd", "disc", "disk", "dvd", "cd"}) {
		const size_t n = std::char_traits<char>::length(name);
		if (low.compare(at, n, name) == 0) {
			pos = at + n;
			break;
		}
	}
	if (pos == std::string::npos) return false;
	while (pos < low.size() && (low[pos] == ' ' || low[pos] == '.' || low[pos] == '-' || low[pos] == '_' || low[pos] == '#')) ++pos;
	const size_t digits = pos;
	while (pos < low.size() && low[pos] >= '0' && low[pos] <= '9') ++pos;
	if (pos == digits || pos - digits > 2 || (pos < low.size() && is_word_char(low[pos]))) return false;
	number = std::atoi(low.substr(digits, pos - digits).c_str());
	if (number == 0) return false;
	end = pos;
	// "... of 2", ".../2"
	size_t more = pos;
	while (more < low.size() && low[more] == ' ') ++more;
	size_t count = std::string::npos;
	if (low.compare(more, 3, "of ") == 0) count = more + 3;
	else if (more < low.size() && low[more] == '/') count = more + 1;
	if (count != std::string::npos) {
		while (count < low.size() && low[count] == ' ') ++count;
		size_t stop = count;
		while (stop < low.size() && low[stop] >= '0' && low[stop] <= '9') ++stop;
		if (stop > count && stop - count <= 2 && (stop == low.size() || !is_word_char(low[stop]))) end = stop;
	}
	return true;
}

std::string trimmed_of_separators(std::string text) {
	while (!text.empty() && is_separator(text.back())) text.pop_back();
	size_t first = 0;
	while (first < text.size() && is_separator(text[first])) ++first;
	return text.substr(first);
}

// Takes what says which disc it is off the end of an album's name: "Album (Disc 2)", "Album CD2",
// "Album [Disc 1 - The Early Years]", "Album - CD 2 - Live". True if there was such an ending;
// `rest` is the name before it (possibly nothing), `subtitle` the disc's own name if it has one.
bool split_disc(const std::string& text, std::string& rest, int& disc, std::string& subtitle) {
	const std::string low = lower_ascii(text);
	size_t last = low.size();
	while (last > 0 && low[last - 1] == ' ') --last;
	if (last == 0) return false;
	// In brackets at the end.
	if (low[last - 1] == ')' || low[last - 1] == ']') {
		const char open = low[last - 1] == ')' ? '(' : '[';
		const size_t start = low.rfind(open, last - 1);
		if (start != std::string::npos) {
			size_t inside = start + 1;
			while (inside < last && low[inside] == ' ') ++inside;
			size_t end = 0;
			int number = 0;
			if (disc_words_at(low, inside, end, number) && end <= last - 1) {
				rest = trimmed_of_separators(text.substr(0, start));
				disc = number;
				subtitle = trimmed_of_separators(text.substr(end, last - 1 - end));
				return true;
			}
		}
	}
	// Without brackets: at the very end, or between dashes or colons with the disc's name behind.
	for (size_t at = last; at-- > 0;) {
		size_t end = 0;
		int number = 0;
		if (!disc_words_at(low, at, end, number)) continue;
		size_t after = end;
		while (after < last && low[after] == ' ') ++after;
		const bool at_end = after >= last || (after == last - 1 && (low[after] == ')' || low[after] == ']'));
		size_t before = at;
		while (before > 0 && low[before - 1] == ' ') --before;
		const bool opened = before > 0 && (low[before - 1] == '(' || low[before - 1] == '[');
		const bool set_off = before > 0 && (low[before - 1] == '-' || low[before - 1] == ':' || low[before - 1] == ',');
		const bool named = after < last && (low[after] == '-' || low[after] == ':');
		if (!(at_end || (set_off && named))) continue;
		if (at_end && after < last && !opened) continue;           // a closing bracket without its opening one
		rest = trimmed_of_separators(text.substr(0, opened ? before - 1 : before));
		disc = number;
		subtitle = at_end ? std::string() : trimmed_of_separators(text.substr(after, last - after));
		return true;
	}
	return false;
}

void split_path(const std::string& path, std::string& folder, std::string& name) {
	const size_t slash = path.rfind('/');
	folder = slash == std::string::npos ? std::string() : path.substr(0, slash);
	name = slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string stem_of(const std::string& name) {
	const size_t dot = name.rfind('.');
	return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

std::string joined(const std::vector<std::string>& names) {
	std::string out;
	for (const std::string& n : names) out += (out.empty() ? "" : " ") + n;
	return out;
}

// Text as the search index holds it, and the last of its columns: what a track is found by beside
// its names, people, album and genres.
std::string indexed(const std::string& text) { return search_words(fold(text)); }
std::string more_words(const std::string& work, const std::string& movement, const std::vector<std::string>& conductors, const std::vector<std::string>& lyricists, const std::string& label,
                       const std::string& file_name, const std::vector<std::string>& performers) {
	return indexed(work + " " + movement + " " + joined(conductors) + " " + joined(lyricists) + " " + label + " " + stem_of(file_name) + " " + joined(performers));
}

// For a LIKE pattern: the text with its special characters taken literally (escape character "\").
std::string like_literal(const std::string& text) {
	std::string out;
	for (const char c : text) {
		if (c == '%' || c == '_' || c == '\\') out.push_back('\\');
		out.push_back(c);
	}
	return out;
}

}  // namespace

std::string album_folder(const std::string& folder) {
	std::string parent, last;
	split_path(folder, parent, last);
	// A folder whose name begins with the disc ("CD1", "Disc 2 of 2", "CD2 - Sessions") is one disc
	// of the album its parent folder holds.
	size_t end = 0;
	int disc = 0;
	if (disc_words_at(lower_ascii(last), 0, end, disc)) return parent;
	std::string rest, subtitle;
	if (!split_disc(last, rest, disc, subtitle)) return folder;
	if (rest.empty()) return parent;
	return parent.empty() ? rest : parent + "/" + rest;
}

std::string without_disc_suffix(const std::string& album_title, int& disc, std::string* disc_subtitle) {
	std::string rest, subtitle;
	int number = 0;
	disc = 0;
	if (!split_disc(album_title, rest, number, subtitle) || rest.empty()) return album_title;
	disc = number;
	if (disc_subtitle) *disc_subtitle = subtitle;
	return rest;
}

std::string format_label(const std::string& format, int rate, int bits, int kbps, bool lossless) {
	char text[64];
	if (bits == 1 && rate >= 1000000) {
		std::snprintf(text, sizeof text, "DSD%d", (int)std::lround(rate / 44100.0));
		return text;
	}
	if (lossless && rate > 0) {
		char khz[16];
		if (rate % 1000 == 0) std::snprintf(khz, sizeof khz, "%d", rate / 1000);
		else std::snprintf(khz, sizeof khz, "%.1f", rate / 1000.0);
		if (bits > 0) std::snprintf(text, sizeof text, "%s %d/%s", format.c_str(), bits, khz);
		else std::snprintf(text, sizeof text, "%s %s kHz", format.c_str(), khz);
		return text;
	}
	if (kbps > 0) {
		std::snprintf(text, sizeof text, "%s %dk", format.c_str(), kbps);
		return text;
	}
	return format;
}

TrackRef TrackRow::ref() const {
	TrackRef r;
	r.path = path;
	r.subtrack = subtrack;
	r.area = area == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
	r.from = from;
	r.to = to;
	return r;
}

std::string TrackRow::format_label() const { return arietta::format_label(format, rate, bits, kbps, lossless); }

// ---------------------------------------------------------------------------------------------

Library::Library(const std::string& db_path) : db_(db_path) {
	// For rules (query.h): names compared without their capitals and accents.
	db_.add_text_function("fold", [](std::string_view text) { return fold(text); });
	// For the step to version 13 (kUpgrades): the search index in the form search_words gives.
	db_.add_text_function("search_words", [](std::string_view text) { return search_words(text); });
	// For "order by random" and the albums at random (query.h).
	db_.add_number_function("at_random", at_random);
	db_.exec("PRAGMA foreign_keys = ON");
	db_.exec("PRAGMA journal_mode = WAL");
	db_.exec("PRAGMA synchronous = NORMAL");
	make_schema();
}

Library::~Library() = default;

int64_t Library::now() const { return clock_ ? clock_() : (int64_t)std::time(nullptr); }

void Library::make_schema() {
	const auto version_now = [&] {
		Statement version = db_.prepare("PRAGMA user_version");
		version.step();
		const int64_t at = version.integer(0);
		version.reset();
		return at;
	};
	int64_t found = version_now();
	if (found == kSchemaVersion) return;
	if (found > kSchemaVersion) throw DbError("library database: this library was made by a newer version of Arietta");
	Transaction all(db_);
	// Another program (or another connection of this one) may have brought it along while this one
	// waited for the lock: the version is read again under it.
	found = version_now();
	if (found == kSchemaVersion) {
		all.commit();
		return;
	}
	if (found > kSchemaVersion) throw DbError("library database: this library was made by a newer version of Arietta");
	if (found == 0) {
		db_.exec(kSchema);
	} else {
		// Only the upgrader holding the write lock may publish the rollback copy.
		keep_a_copy(found);
		// Some files of the first version are from before a track could be a part of a file
		// (albums in one file with a cue sheet): the two columns for that went in without a new
		// version number, which must not happen again.
		bool has_parts = false;
		Statement columns = db_.prepare("PRAGMA table_info(tracks)");
		while (columns.step()) has_parts = has_parts || columns.text(1) == "part_from";
		columns.reset();
		if (!has_parts) db_.exec("ALTER TABLE tracks ADD COLUMN part_from REAL NOT NULL DEFAULT 0; ALTER TABLE tracks ADD COLUMN part_to REAL NOT NULL DEFAULT 0;");
	}
	for (const Upgrade& step : kUpgrades)
		if (step.to > std::max<int64_t>(found, 1)) db_.exec(step.sql);
	if (found > 0 && found < 21) put_names_right();
	db_.exec(("PRAGMA user_version = " + std::to_string(kSchemaVersion)).c_str());
	all.commit();
}

// Until version 21 a file that was renamed or moved unread kept the title, artist and album its old name and
// folder had given it, and was found by its old name alone. Those are read again by the next scan;
// a tagged one's words to find it by are written here.
void Library::put_names_right() {
	Statement again = db_.prepare("UPDATE files SET again = 1 WHERE id = ?");
	Statement all = db_.prepare("SELECT t.file, f.path, f.name, t.subtrack, t.title, t.artist, t.album_title, t.album_artist, t.track, t.date, t.guessed, f.fingerprint IS NULL,"
	                            " EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id AND e.field = 'title')"
	                            " FROM tracks t JOIN files f ON f.id = t.file WHERE t.aside = 0 AND f.problem IS NULL"
	                            " AND (t.guessed <> 0 OR t.artist IS NULL OR t.album_title IS NULL OR t.track = 0 OR f.fingerprint IS NULL)");
	while (all.step()) {
		const bool part = all.integer(3) >= 0;
		const std::string title = all.text(4), artist = all.text(5), album = all.text(6), date = all.text(9);
		const int track = (int)all.integer(8), guessed = (int)all.integer(10);
		// What came from its tags or the listener; a title that did not is the file's name as it was.
		const bool named = part || (guessed & GuessedTitle) == 0;
		const bool by_file = !part && named && all.integer(11) != 0 && all.integer(12) == 0;
		Tags tags;
		if (named && !by_file) tags.title = title;
		if (!(guessed & GuessedArtist) && !artist.empty()) tags.artists = {artist};
		if (!(guessed & GuessedAlbum)) tags.album = album;
		if (!(guessed & GuessedDate)) tags.date = date;
		if (!(guessed & GuessedTrack)) tags.track = track;
		const int now = fill_from_path(all.text(1), part, tags);
		int disc = 0;
		if (now != guessed || (by_file && title != stem_of(all.text(2))) || ((now & GuessedTitle) && tags.title != title) || ((now & GuessedArtist) && tags.artist_text() != artist) ||
		    ((now & GuessedAlbum) && (without_disc_suffix(tags.album, disc) != album || (!tags.album_artists.empty() && !means_various_artists(tags.album_artists[0]) && tags.album_artist_text() != all.text(7)))) ||
		    ((now & GuessedDate) && tags.date != date) || ((now & GuessedTrack) && tags.track != track))
			again.bind(1, all.integer(0)).run();
	}
	all.reset();
	std::map<std::string, std::vector<int64_t>> misnamed;      // by the file's name
	Statement words = db_.prepare("SELECT t.id, f.name, s.more FROM tracks t JOIN files f ON f.id = t.file JOIN track_search s ON s.rowid = t.id");
	while (words.step()) {
		const std::string name = words.text(1), own = indexed(stem_of(name));
		if (!own.empty() && (" " + words.text(2) + " ").find(" " + own + " ") == std::string::npos) misnamed[name].push_back(words.integer(0));
	}
	words.reset();
	for (const auto& [name, tracks] : misnamed) find_by_name(tracks, name);
	write_words();
}

void Library::keep_a_copy(int64_t version) {
	const std::string file = db_.file();
	if (file.empty()) return;
	const fs::path path(file);
	const std::string name = path.filename().string() + ".before-v";
	const fs::path copy = path.parent_path() / (name + std::to_string(version));
	// VACUUM INTO can leave an empty or partial file after an error or interruption.
	// Always take a fresh snapshot, even when retrying an earlier failed upgrade.
	const fs::path pending = path.parent_path() / (name + std::to_string(version) + ".part");
	std::error_code fault;
	try {
		// VACUUM needs a separate connection outside the transaction. No other writer
		// can change the source between this snapshot and the schema changes.
		Db reader(file, Db::Opening::ReadOnly);
		fs::remove(pending);
		reader.prepare("VACUUM INTO ?").bind(1, pending.generic_string()).run();
		fs::rename(pending, copy);
	} catch (const std::exception& e) {
		fs::remove(pending, fault);
		throw DbError(std::string("library database: no copy of it as it was could be kept before bringing it along (") + e.what() + ")");
	}
	// Retire only numbered copies, and only after the new copy is complete.
	for (const fs::directory_entry& other : fs::directory_iterator(path.parent_path(), fault)) {
		const std::string seen = other.path().filename().string();
		if (seen.starts_with(name) && seen.size() > name.size() && seen.find_first_not_of("0123456789", name.size()) == std::string::npos && other.path() != copy)
			fs::remove(other.path(), fault);
	}
}

void Library::tidy() {
	if (depth_ > 0) return;
	try {
		db_.exec("PRAGMA wal_checkpoint(TRUNCATE)");
	} catch (const DbError&) {
		// Someone else reads just now: next time.
	}
}

Library::Bulk::Bulk(Library& library) : library_(library) {
	library_.db_.exec("PRAGMA cache_size = -65536");
	library_.db_.exec("PRAGMA wal_autocheckpoint = 8000");
}

Library::Bulk::~Bulk() {
	try {
		library_.db_.exec("PRAGMA wal_autocheckpoint = 1000");
		library_.db_.exec("PRAGMA cache_size = -2000");
	} catch (const DbError&) {
	}
}

// The statement first, then the count: a BEGIN that fails ("database is locked") leaves the
// connection as it was. (Counted first, one such failure left every later change of the session
// outside any transaction, and tidy() never brought the log into the file again.) A change inside
// another is only counted: a savepoint for each would halve the speed of a scan, which stores
// every file as a change of its own inside its batch.
void Library::begin() {
	if (depth_ == 0) {
		db_.exec("BEGIN IMMEDIATE");
		spoilt_ = false;
	}
	++depth_;
}

void Library::write_words() {
	Statement more = db_.prepare("UPDATE track_search SET more = ? WHERE rowid = ?");
	for (const auto& [id, words] : more_due_)
		if (!words_due_.count(id)) more.bind(1, words).bind(2, id).run();
	more_due_.clear();
	if (words_due_.empty()) return;
	Statement old = db_.prepare("DELETE FROM track_search WHERE rowid = ?");
	// Asked by itself: as a part of the INSERT it would be a statement that can fail part way.
	Statement there = db_.prepare("SELECT 1 FROM tracks WHERE id = ?");
	Statement add = db_.prepare("INSERT INTO track_search (rowid, title, artist, album, composer, genre, more) VALUES (?, ?, ?, ?, ?, ?, ?)");
	for (const auto& [id, words] : words_due_) {
		old.bind(1, id).run();
		// A track may have gone again within the same change.
		const bool stays = there.bind(1, id).step();
		there.reset();
		if (!stays) continue;
		add.bind(1, id);
		for (int i = 0; i < (int)words.size(); ++i) add.bind(i + 2, words[(size_t)i]);
		add.run();
	}
	words_due_.clear();
}

// The albums a change touched go into the file with the change itself: whoever finishes the round
// (finish_changes) puts them together, also where this program ends before it gets there.
void Library::keep_touched() {
	if (touched_albums_.empty()) return;
	Statement add = db_.prepare("INSERT OR IGNORE INTO albums_due (album) VALUES (?)");
	for (const int64_t album : touched_albums_) add.bind(1, album).run();
}

void Library::commit() {
	if (depth_ <= 0) return;
	if (depth_ > 1) {
		--depth_;
		return;
	}
	if (spoilt_) {
		undo(0);
		throw DbError("library: a part of this change failed, so none of it was kept");
	}
	settle_taken_back();
	write_words();
	keep_touched();
	db_.exec("COMMIT");
	depth_ = 0;
	touched_albums_.clear();
}

// Back to depth `to`. From the outermost change everything since BEGIN is undone; a part of a
// change cannot be undone by itself, so it spoils the whole, which its commit() then undoes.
void Library::undo(int to) {
	if (depth_ <= to) return;
	depth_ = to;
	if (to > 0) {
		spoilt_ = true;
		return;
	}
	spoilt_ = false;
	words_due_.clear();
	more_due_.clear();
	touched_albums_.clear();
	for (auto& names : taken_back_) names.clear();
	try {
		db_.exec("ROLLBACK");
	} catch (const DbError&) {
		// SQLite may have undone the transaction itself (a full disk): nothing is open any more.
	}
}

Library::Together::Together(Library& library) : library_(library), depth_(library.depth_) { library_.begin(); }

Library::Together::~Together() {
	if (!done_) library_.undo(depth_);
}

void Library::Together::done() {
	library_.commit();
	done_ = true;
}

// --- Folders -------------------------------------------------------------------------------------

int64_t Library::add_root(const std::string& path) {
	std::string clean = kept_path(path);
	while (clean.size() > 1 && clean.back() == '/') clean.pop_back();
	Statement find = db_.prepare("SELECT id FROM roots WHERE path = ?");
	find.bind(1, clean);
	if (find.step()) return find.integer(0);
	Statement add = db_.prepare("INSERT INTO roots (path, added) VALUES (?, ?)");
	add.bind(1, clean).bind(2, now()).run();
	return db_.last_id();
}

Library::Relocation Library::look_at_relocation(int64_t root, const std::string& to_in, const std::function<bool()>& cancelled) {
	Relocation out;
	std::string to = kept_path(to_in);
	while (to.size() > 1 && to.back() == '/') to.pop_back();
	const std::string base = to == "/" ? std::string() : to;
	out.root = root;
	out.to = to;
	struct File {
		int64_t id, size;
		std::string path, signature;
	};
	std::vector<File> files;
	{
		Statement all = db_.prepare("SELECT id, size, path, COALESCE(signature, '') FROM files WHERE root = ? ORDER BY path");
		all.bind(1, root);
		while (all.step()) files.push_back({all.integer(0), all.integer(1), all.text(2), all.text(3)});
	}
	for (const auto& [id, size, path, signature] : files) {
		if (cancelled && cancelled()) {
			out.cancelled = true;
			break;
		}
		++out.known;
		std::error_code ec;
		const std::string full = base + "/" + path;
		const uintmax_t now_size = fs::file_size(fs::path(full), ec);
		if (ec) {
			++out.not_there;
			if (out.not_there_first.size() < 20) out.not_there_first.push_back(path);
		} else {
			// (Where the signature says little, the file is read again: nothing is lost by that.)
			const FileSignature now = (int64_t)now_size == size && !signature.empty() ? sign_file(full, signature_kind(signature)) : FileSignature{};
			if (now.strong && now.text == signature) ++out.there;
			else out.reread.push_back(id);
		}
	}
	return out;
}

bool Library::relocate_root(const Relocation& preview) {
	const int64_t root = preview.root;
	const std::string& to = preview.to;
	if (preview.cancelled || to.empty() || (!preview.there && preview.reread.empty())) return false;
	Together change(*this);
	std::string from;
	{
		Statement find = db_.prepare("SELECT path FROM roots WHERE id = ?");
		find.bind(1, root);
		if (!find.step()) return false;
		from = find.text(0);
	}
	if (from == to) return true;
	{
		Statement taken = db_.prepare("SELECT 1 FROM roots WHERE path = ?");
		taken.bind(1, to);
		if (taken.step()) return false;
	}
	const std::string old_base = from == "/" ? std::string() : from, new_base = to == "/" ? std::string() : to;
	db_.prepare("UPDATE roots SET path = ? WHERE id = ?").bind(1, to).bind(2, root).run();
	// A replacement can have the same size and timestamp. Force the next scan to read it
	// even then, without touching the old library if the listener cancels the preview.
	Statement again = db_.prepare("UPDATE files SET again = 1 WHERE root = ? AND id = ?");
	for (int64_t id : preview.reread) again.bind(1, root).bind(2, id).run();
	// Full paths kept beside the rows: where a playlist's entry was, the album's picture.
	db_.prepare("UPDATE playlist_items SET path = ?2 || substr(path, length(?1) + 1) WHERE track IN (SELECT t.id FROM tracks t JOIN files f ON f.id = t.file WHERE f.root = ?3)"
	            " AND substr(path, 1, length(?1) + 1) = ?1 || '/'")
		.bind(1, old_base).bind(2, new_base).bind(3, root).run();
	// Those of files the library has forgotten since, which are looked for by their place (relink_playlists); not what lies in a library
	// folder inside this one.
	db_.prepare("UPDATE playlist_items SET path = ?2 || substr(path, length(?1) + 1) WHERE track IS NULL AND substr(path, 1, length(?1) + 1) = ?1 || '/'"
	            " AND NOT EXISTS (SELECT 1 FROM roots r WHERE r.id <> ?3 AND length(r.path) > length(?1) AND substr(playlist_items.path, 1, length(r.path) + 1) = r.path || '/')")
		.bind(1, old_base).bind(2, new_base).bind(3, root).run();
	db_.prepare("UPDATE albums SET cover = ?2 || substr(cover, length(?1) + 1) WHERE substr(cover, 1, length(?1) + 1) = ?1 || '/'"
	            " AND id IN (SELECT t.album FROM tracks t JOIN files f ON f.id = t.file WHERE f.root = ?3)")
		.bind(1, old_base).bind(2, new_base).bind(3, root).run();
	change.done();
	return true;
}

std::vector<TrackRef> Library::refs_in_root(int64_t root) {
	std::vector<TrackRef> refs;
	Statement tracks = db_.prepare("SELECT f.path, t.subtrack, t.area FROM files f JOIN tracks t ON t.file = f.id WHERE f.root = ?");
	tracks.bind(1, root);
	while (tracks.step()) {
		refs.push_back({tracks.text(0), (int)tracks.integer(1), tracks.integer(2) == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo});
	}
	return refs;
}

std::vector<Library::Root> Library::roots() {
	std::vector<Root> out;
	Statement all = db_.prepare("SELECT id, path, COALESCE(last_scan, 0) FROM roots ORDER BY path");
	while (all.step()) out.push_back({all.integer(0), all.text(1), all.integer(2)});
	return out;
}

void Library::remove_root(int64_t id) {
	Together change(*this);
	Statement albums = db_.prepare("SELECT DISTINCT t.album FROM tracks t JOIN files f ON f.id = t.file WHERE f.root = ? AND t.album IS NOT NULL");
	albums.bind(1, id);
	while (albums.step()) touched_albums_.insert(albums.integer(0));
	db_.prepare("DELETE FROM roots WHERE id = ?").bind(1, id).run();
	db_.prepare("DELETE FROM numbers WHERE kind = 'looked ' || ?1 OR kind GLOB 'disk ' || ?1 || ' *'").bind(1, id).run();
	finish_changes(-1);                                   // (what else has been away for long is for a scan to forget)
	change.done();
}

int64_t Library::tracks_in_root(int64_t id) {
	Statement count = db_.prepare("SELECT COUNT(*) FROM tracks t JOIN files f ON f.id = t.file WHERE f.root = ?");
	count.bind(1, id);
	return count.step() ? count.integer(0) : 0;
}

void Library::begin_scan() {
	Statement s = db_.prepare("SELECT given + 1 FROM numbers WHERE kind = 'scan'");
	s.step();
	scan_ = s.integer(0);
	s.reset();
	count_days();
}

// How long a file has been away is counted from scan to scan. Two weeks between one and the next count as what they are; more
// than that as one day, since nobody can tell a long holiday from a computer whose clock is wrong for a day (1970 behind an empty
// battery, or a year ahead), which would have the library forget what went the week before. Kept among the numbers: "days <the clock>" = the count at that moment, a row for each day
// with a scan, and "counted" = the clock at the last of them.
namespace {
constexpr int64_t kDay = 86400;
int64_t counted(int64_t between) { return between <= 0 ? 0 : between <= 14 * kDay ? between : kDay; }
}

void Library::count_days() {
	Together change(*this);
	const int64_t at = now();
	Statement find = db_.prepare("SELECT n.given, d.given FROM numbers n JOIN numbers d ON d.kind = 'days ' || n.given WHERE n.kind = 'counted'");
	int64_t last = 0, count = 0;
	const bool begun = find.step();
	if (begun) {
		last = find.integer(0);
		count = find.integer(1);
	} else {
		Statement scanned = db_.prepare("SELECT MAX(last_scan) FROM roots");
		last = count = scanned.step() && scanned.integer(0) > 0 ? scanned.integer(0) : at;
	}
	find.reset();
	const auto note = [&](int64_t clock, int64_t counted) {
		db_.prepare("INSERT INTO numbers (kind, given) VALUES ('days ' || ?1, ?2) ON CONFLICT (kind) DO UPDATE SET given = excluded.given").bind(1, clock).bind(2, counted).run();
		db_.prepare("INSERT INTO numbers (kind, given) VALUES ('counted', ?1) ON CONFLICT (kind) DO UPDATE SET given = excluded.given").bind(1, clock).run();
	};
	if (!begun) note(last, count);
	if (at - last >= kDay || last - at >= kDay) {
		count += arietta::counted(at - last);
		note(at, count);
		db_.prepare("DELETE FROM numbers WHERE kind GLOB 'days *' AND given < ? AND kind <> 'days ' || ?").bind(1, count - 100 * kDay).bind(2, at).run();
	}
	change.done();
}

// For how many seconds, so counted, a file has been away that has been gone since `since`.
std::function<int64_t(int64_t since)> Library::days_away() {
	std::map<int64_t, int64_t> days;       // the count, by the clock
	int64_t last = 0, first = 0;
	Statement all = db_.prepare("SELECT CAST(substr(kind, 6) AS INTEGER), given FROM numbers WHERE kind GLOB 'days *'");
	while (all.step()) days.emplace(all.integer(0), all.integer(1));
	Statement counted = db_.prepare("SELECT given FROM numbers WHERE kind = 'counted'");
	if (counted.step()) last = counted.integer(0);
	const int64_t at = now();
	if (!days.count(last)) return [at](int64_t since) { return at - since; };
	const int64_t is = days.at(last) + arietta::counted(at - last);
	first = std::min_element(days.begin(), days.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
	return [days = std::move(days), is, first](int64_t since) {
		const auto next = days.upper_bound(since);
		// (Gone before there was a count, or before what is kept of it: as long before as the clock said.)
		if (next == days.begin()) return is - days.at(first) + std::max<int64_t>(0, first - since);
		const auto& [clock, count] = *std::prev(next);
		return is - count - std::min(since - clock, kDay);
	};
}

void Library::end_scan() { db_.prepare("UPDATE numbers SET given = MAX(given, ?) WHERE kind = 'scan'").bind(1, scan_).run(); }

int64_t Library::tracks_of_ones_own(int64_t root) {
	Statement count = db_.prepare("SELECT COUNT(*) FROM tracks t JOIN files f ON f.id = t.file WHERE f.root = ? AND (COALESCE(t.rating, 0) <> COALESCE(t.file_rating, 0)"
	                              " OR t.play_count > 0 OR t.skip_count > 0 OR EXISTS (SELECT 1 FROM notes n WHERE n.track = t.id) OR EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id)"
	                              " OR EXISTS (SELECT 1 FROM left_off l WHERE l.track = t.id) OR EXISTS (SELECT 1 FROM editions g WHERE g.track = t.id))");
	count.bind(1, root);
	return count.step() ? count.integer(0) : 0;
}

void Library::scanned(int64_t root) { db_.prepare("UPDATE roots SET last_scan = ? WHERE id = ?").bind(1, now()).bind(2, root).run(); }

// --- For the scanner -----------------------------------------------------------------------------

int64_t Library::looked_at(int64_t root) {
	Statement s = db_.prepare("SELECT given FROM numbers WHERE kind = 'looked ' || ?");
	s.bind(1, root);
	return s.step() ? s.integer(0) : 0;
}

void Library::set_looked_at(int64_t root, int64_t when, bool whole) {
	if (whole) {
		db_.prepare("INSERT INTO numbers (kind, given) VALUES ('looked ' || ?1, ?2) ON CONFLICT (kind) DO UPDATE SET given = excluded.given").bind(1, root).bind(2, when).run();
		db_.prepare("DELETE FROM numbers WHERE kind = 'partly ' || ?").bind(1, root).run();
	} else {
		db_.prepare("INSERT OR REPLACE INTO numbers (kind, given) VALUES ('partly ' || ?1, ?2)").bind(1, root).bind(2, when).run();
	}
}

bool Library::partly_looked_at(int64_t root) {
	Statement s = db_.prepare("SELECT 1 FROM numbers WHERE kind = 'partly ' || ?");
	s.bind(1, root);
	return s.step();
}

std::set<std::string> Library::disks_in(int64_t root) {
	std::set<std::string> out;
	const std::string of = "disk " + std::to_string(root) + " ";
	Statement s = db_.prepare("SELECT substr(kind, length(?1) + 1) FROM numbers WHERE substr(kind, 1, length(?1)) = ?1");
	s.bind(1, of);
	while (s.step()) out.insert(s.text(0));
	return out;
}

void Library::set_disks_in(int64_t root, const std::set<std::string>& mounted) {
	std::set<std::string> folders;
	Statement any = db_.prepare("SELECT 1 FROM files WHERE root = ?1 AND path > ?2 || '/' AND path < ?2 || '0' LIMIT 1");
	for (const std::string& folder : mounted) {
		any.bind(1, root).bind(2, folder);
		if (any.step()) folders.insert(folder);
		any.reset();
	}
	if (disks_in(root) == folders) return;
	Together change(*this);
	const std::string of = "disk " + std::to_string(root) + " ";
	db_.prepare("DELETE FROM numbers WHERE substr(kind, 1, length(?1)) = ?1").bind(1, of).run();
	for (const std::string& folder : folders) db_.prepare("INSERT INTO numbers (kind, given) VALUES (?, 1)").bind(1, of + folder).run();
	change.done();
}

std::set<std::pair<int64_t, int64_t>> Library::sizes_and_times_of_several() {
	// (In memory: put in order by the database it takes three times as long.)
	std::unordered_map<uint64_t, std::pair<uint64_t, bool>> seen;      // of a size and a time: the bytes met first, and whether there were others
	Statement all = db_.prepare("SELECT size, mtime, signature FROM files WHERE signature IS NOT NULL");
	std::set<std::pair<int64_t, int64_t>> out;
	while (all.step()) {
		const int64_t size = all.integer(0), time = all.integer(1);
		const uint64_t bytes = std::hash<std::string>()(all.text(2));
		const auto [at, first] = seen.emplace((uint64_t)size * 0x9e3779b97f4a7c15u ^ (uint64_t)time, std::pair(bytes, false));
		if (!first && at->second.first != bytes) out.emplace(size, time);
	}
	return out;
}

void Library::sign_anew(int64_t file, const std::string& signature) { db_.prepare("UPDATE files SET signature = ? WHERE id = ?").bind(1, signature).bind(2, file).run(); }

void Library::read_file_again(int64_t file) { db_.prepare("UPDATE files SET again = 1 WHERE id = ?").bind(1, file).run(); }

bool Library::has_older_signatures() {
	Statement s = db_.prepare("SELECT 1 FROM files WHERE signature < 's5:' AND signature > 's' LIMIT 1");
	return s.step();
}

std::unordered_map<int64_t, double> Library::lengths_of_files() {
	std::unordered_map<int64_t, double> out;
	Statement all = db_.prepare("SELECT file, TOTAL(seconds) FROM tracks WHERE aside = 0 GROUP BY file");
	while (all.step()) out.emplace(all.integer(0), all.real(1));
	return out;
}

void Library::came_now(int64_t file) { db_.prepare("UPDATE files SET came = ? WHERE id = ?").bind(1, scan_).bind(2, file).run(); }

std::unordered_map<std::string, Library::KnownFile> Library::known_files(int64_t root) {
	std::unordered_map<std::string, KnownFile> out;
	// Retry images rejected by the old SACD-only reader once, even if the image has not changed.
	Statement all = db_.prepare("SELECT path, id, size, CASE WHEN problem = 'not an SACD image' THEN -1 ELSE mtime END, missing_since IS NOT NULL, COALESCE(fingerprint, ''), COALESCE(signature, ''), came, added, again,"
	                            " CASE WHEN problem IS NULL THEN 0 WHEN EXISTS (SELECT 1 FROM tracks t WHERE t.file = files.id AND t.aside = 0) THEN 1 ELSE 2 END FROM files WHERE root = ?");
	all.bind(1, root);
	while (all.step())
		out.emplace(all.text(0), KnownFile{all.integer(1), all.integer(2), all.integer(3), all.integer(4) != 0, all.text(5), all.text(6), all.integer(7), all.integer(8), all.integer(9) != 0, all.integer(10) == 1, all.integer(10) == 2});
	return out;
}

std::string Library::fingerprint(const FileRecord& record) {
	if (record.tracks.empty()) return {};
	if (record.tracks.size() == 1) {
		const Tags& t = record.tracks[0].tags;
		if (!t.mb_recording_id.empty() && !t.mb_album_id.empty()) return "mb:" + t.mb_recording_id + "/" + t.mb_album_id;
		if (t.title.empty() || record.tracks[0].audio.seconds <= 0) return {};
		return "t:" + fold(t.title) + "|" + fold(t.artist_text()) + "|" + fold(t.album) + "|" + std::to_string(t.disc) + "." + std::to_string(t.track) + "|" +
		       std::to_string((long long)std::llround(record.tracks[0].audio.seconds));
	}
	double seconds = 0;
	for (const TrackRecord& t : record.tracks) seconds += t.audio.seconds;
	const Tags& first = record.tracks[0].tags;
	if (first.album.empty() || seconds <= 0) return {};
	return "d:" + fold(first.album) + "|" + fold(first.album_artist_text()) + "|" + std::to_string(record.tracks.size()) + "|" + std::to_string((long long)std::llround(seconds));
}

Library::FileSaid Library::what_it_says(const FileRecord& record) {
	FileSaid out;
	for (const TrackRecord& t : record.tracks) {
		out.seconds += t.audio.seconds;
		out.rate = std::max(out.rate, t.audio.rate);
		out.channels = std::max(out.channels, t.audio.channels);
	}
	if (record.tracks.size() == 1) {
		const Tags& t = record.tracks[0].tags;
		out.title = fold(t.title);
		out.artist = fold(t.artist_text());
		out.album = fold(t.album);
	}
	return out;
}

Library::FileSaid Library::what_it_said(int64_t file) {
	FileSaid out;
	int64_t tracks = 0;
	{
		// (All of them are aside where the file could not be read since.)
		Statement s = db_.prepare("SELECT COUNT(*), TOTAL(seconds), MAX(rate), MAX(channels) FROM tracks t WHERE file = ?1 AND (aside = 0 OR NOT EXISTS (SELECT 1 FROM tracks x WHERE x.file = ?1 AND x.aside = 0))");
		s.bind(1, file);
		if (s.step()) {
			tracks = s.integer(0);
			out.seconds = s.real(1);
			out.rate = (int)s.integer(2);
			out.channels = (int)s.integer(3);
		}
	}
	if (tracks != 1) return out;
	Statement s = db_.prepare("SELECT COALESCE(f.fingerprint, ''), t.title, COALESCE(t.artist, ''), COALESCE(t.album_title, ''), t.guessed, f.name, t.id FROM tracks t JOIN files f ON f.id = t.file WHERE f.id = ?");
	s.bind(1, file);
	if (!s.step()) return out;
	const std::string print = s.text(0);
	if (print.starts_with("t:")) {
		// As the tags had it, whatever was put right since (fingerprint()).
		const size_t first = print.find('|'), second = print.find('|', first + 1), third = print.find('|', second + 1);
		if (third == std::string::npos) return out;
		out.title = print.substr(2, first - 2);
		out.artist = print.substr(first + 1, second - first - 1);
		out.album = print.substr(second + 1, third - second - 1);
	} else {
		// (There is none of a file that does not say how long it is, either.)
		std::set<std::string> put_right;
		for (const auto& [field, value] : corrections(s.integer(6))) put_right.insert(field);
		const int64_t guessed = s.integer(4);
		if (!put_right.count("title") && !(guessed & GuessedTitle) && s.text(1) != stem_of(s.text(5))) out.title = fold(s.text(1));
		if (!put_right.count("artist") && !(guessed & GuessedArtist)) out.artist = fold(s.text(2));
		if (!put_right.count("album") && !(guessed & GuessedAlbum)) out.album = fold(s.text(3));
	}
	return out;
}

bool Library::FileSaid::as_long(const FileSaid& other) const {
	return seconds > 0 && std::fabs(seconds - other.seconds) <= 0.02 && rate == other.rate && channels == other.channels;
}

namespace {

// Two folded names that may be one, spelt in two ways: one is some of the other's words ("song", "song remastered"), or few
// letters are others; not where the figures are ("part 1", "part 2", "part 10"), but for a year more ("song 2011 remaster").
bool may_be_one_name(const std::string& a, const std::string& b) {
	const auto figures = [](const std::string& name) {
		std::multiset<std::string> out;
		for (size_t at = 0; (at = name.find_first_of("0123456789", at)) != std::string::npos;) {
			const size_t to = std::min(name.size(), name.find_first_not_of("0123456789", at));
			out.insert(name.substr(at, to - at));
			at = to;
		}
		return out;
	};
	const std::multiset<std::string> of_a = figures(a), of_b = figures(b);
	std::vector<std::string> more;
	std::set_symmetric_difference(of_a.begin(), of_a.end(), of_b.begin(), of_b.end(), std::back_inserter(more));
	if (std::any_of(more.begin(), more.end(), [](const std::string& f) { return f.size() != 4 || (f[0] != '1' && f[0] != '2'); })) return false;
	if ((" " + a + " ").find(" " + b + " ") != std::string::npos || (" " + b + " ").find(" " + a + " ") != std::string::npos) return true;
	if (!more.empty()) return false;
	const size_t most = std::min<size_t>(200, std::max<size_t>(1, std::min(a.size(), b.size()) / 4));
	if (std::max(a.size(), b.size()) - std::min(a.size(), b.size()) > most) return false;
	std::vector<size_t> row(b.size() + 1);
	for (size_t j = 0; j <= b.size(); ++j) row[j] = j;
	for (size_t i = 1; i <= a.size(); ++i) {
		size_t before = row[0]++;
		for (size_t j = 1; j <= b.size(); ++j) {
			const size_t here = std::min({row[j] + 1, row[j - 1] + 1, before + (a[i - 1] != b[j - 1])});
			before = row[j];
			row[j] = here;
		}
	}
	return row.back() <= most;
}

}  // namespace

bool Library::FileSaid::called_otherwise(const FileSaid& other) const {
	return (!title.empty() && !other.title.empty() && !may_be_one_name(title, other.title)) || (!artist.empty() && !other.artist.empty() && !may_be_one_name(artist, other.artist));
}

bool Library::FileSaid::another_song(const FileSaid& other) const {
	if (title.empty() || artist.empty() || other.title.empty() || other.artist.empty() || seconds <= 0 || other.seconds <= 0) return false;
	if (std::fabs(seconds - other.seconds) <= 8 + 0.03 * std::max(seconds, other.seconds)) return false;
	return called_otherwise(other);
}

namespace {

// What a person is known by (person_key): the folded name; of signs alone ("!!!", "+/-"), of which folding leaves
// nothing, the name as it is.
std::string trim_spaces(const std::string& text) {
	const size_t first = text.find_first_not_of(" \t\r\n");
	return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string person_key(const std::string& name) {
	const std::string folded = fold(name);
	return folded.empty() ? trim_spaces(name) : folded;
}

}  // namespace

void Library::reread_without_artist() {
	db_.prepare("UPDATE files SET again = 1 WHERE again = 0 AND id IN (SELECT t.file FROM tracks t WHERE t.present = 1 AND TRIM(COALESCE(t.artist, '')) != ''"
	            " AND NOT EXISTS (SELECT 1 FROM credits c WHERE c.track = t.id AND c.role = ?))")
	    .bind(1, (int)Role::Artist)
	    .run();
}

int64_t Library::person_id(const std::string& name, const std::string& sort_name, int64_t track, bool corrected) {
	const std::string key = person_key(name);
	if (key.empty()) return 0;
	// The one entry for albums of many artists has one name, however a file writes it.
	const std::string& shown = key == kManyArtists ? "Various Artists" : name;
	Statement find = db_.prepare("SELECT id, name FROM people WHERE key = ?");
	find.bind(1, key);
	if (find.step()) {
		spelt(0, find.integer(0), find.text(1), shown, track, corrected);
		return find.integer(0);
	}
	Statement add = db_.prepare("INSERT INTO people (key, name, sort) VALUES (?, ?, ?)");
	add.bind(1, key).bind(2, shown).bind(3, sort_key(sort_name.empty() ? name : sort_name)).run();
	return db_.last_id();
}

int64_t Library::genre_id(const std::string& name, int64_t track, bool corrected) {
	const std::string key = fold(name);
	if (key.empty()) return 0;
	Statement find = db_.prepare("SELECT id, name FROM genres WHERE key = ?");
	find.bind(1, key);
	if (find.step()) {
		spelt(1, find.integer(0), find.text(1), name, track, corrected);
		return find.integer(0);
	}
	Statement add = db_.prepare("INSERT INTO genres (key, name) VALUES (?, ?)");
	add.bind(1, key).bind(2, name).run();
	return db_.last_id();
}

// --- How a name is spelt in the lists ---
// What the listener wrote goes first (a correction in nothing but capitals seemed not to have been
// taken), then what most of the tracks' files write. How files write it is kept beside the corrected tracks
// (a row of track_tags that no file and no rule can name), so that a correction taken back leaves
// nothing of itself: the library keeps the text of a track's artists only, and for a composer or a
// genre nothing else would say what the list showed before.

void Library::spelt(int kind, int64_t id, const std::string& shown, const std::string& name, int64_t track, bool corrected) {
	const auto known = respelt_[kind].find(id);
	if (known != respelt_[kind].end())
		for (auto& [spelling, tracks] : known->second.tracks) tracks.erase(track);
	if (track == 0 || (name == shown && !corrected)) return;
	Spellings& s = respelt_[kind][id];
	if (!corrected) s.tracks[name].insert(track);          // (a correction says nothing of what files write)
	s.due = true;
}

std::array<Library::Said, 2> Library::said_by_listener() {
	std::array<Said, 2> out;
	std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> taken_apart;   // a correction's names, with their keys
	Statement all = db_.prepare("SELECT track, field, value FROM track_edits WHERE field IN ('artist', 'albumartist', 'composer', 'genre')");
	while (all.step()) {
		const std::string value = all.text(2);
		const auto [names, first] = taken_apart.try_emplace(value);
		if (first)
			for (const std::string& name : names_in(value))
				if (std::string key = fold(name); !key.empty()) names->second.emplace_back(std::move(key), name);
		const int64_t track = all.integer(0);
		Said& said = out[all.text(1) == "genre" ? 1 : 0];
		for (const auto& [key, name] : names->second) {
			std::vector<int64_t>& tracks = said[key][name];
			if (tracks.empty() || tracks.back() != track) tracks.push_back(track);
		}
	}
	return out;
}

namespace {

// Beside a corrected track: how the list would show this name without the corrections.
std::string key_before(int kind, const std::string& key) { return std::string(1, kOwnTag) + (kind == 0 ? "person " : "genre ") + key; }

}  // namespace

// What most tracks' files write of an artist or album artist, by the text the tracks keep where it is
// that one name; `current` where as many write it as anything else. "" where no text tells. Files that
// are gone count only where none is there.
std::string Library::spelt_by_texts(int64_t person, const std::string& key, const std::string& current) {
	Statement texts = db_.prepare("SELECT text, SUM(here), SUM(n) FROM ("
	                              "SELECT t.artist AS text, SUM(t.present) AS here, COUNT(*) AS n FROM credits c JOIN tracks t ON t.id = c.track WHERE c.person = ?1 AND c.role = 1 AND t.artist IS NOT NULL"
	                              " AND NOT EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id AND e.field = 'artist') GROUP BY t.artist"
	                              " UNION ALL SELECT t.album_artist, SUM(t.present), COUNT(*) FROM credits c JOIN tracks t ON t.id = c.track WHERE c.person = ?1 AND c.role = 2 AND t.album_artist IS NOT NULL"
	                              " AND NOT EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id AND e.field = 'albumartist') GROUP BY t.album_artist"
	                              ") GROUP BY text ORDER BY text");
	texts.bind(1, person);
	std::string best;
	std::pair<int64_t, int64_t> most{0, 0};
	while (texts.step()) {
		const std::string text = texts.text(0);
		if (fold(text) != key) continue;                   // several artists in one text
		const int64_t here = texts.integer(1);
		const std::pair<int64_t, int64_t> tracks{here, here > 0 ? 0 : texts.integer(2)};
		if (tracks < most || (tracks == most && text != current)) continue;
		most = tracks;
		best = text;
	}
	return best;
}

// `gone`: the listener's words for it that have just been taken back;
// `met`: what files were found to write, null for not to ask them now (they are read at the next scan).
void Library::settle_spelling(int kind, int64_t id, const std::string& shown, const std::string& key, const Said& said, const TakenBack& gone, const Spellings* met) {
	if (kind == 0 && key == kManyArtists) return;
	// The listener's own, of the tracks that have been read with them.
	std::map<std::string, std::vector<int64_t>> own;
	std::unordered_set<int64_t> own_there;
	if (const auto it = said.find(key); it != said.end()) {
		Statement names = db_.prepare(kind == 0 ? "SELECT t.present FROM credits c INDEXED BY credits_track JOIN tracks t ON t.id = c.track WHERE c.track = ? AND c.person = ? LIMIT 1"
		                                        : "SELECT t.present FROM track_genres g INDEXED BY track_genres_track JOIN tracks t ON t.id = g.track WHERE g.track = ? AND g.genre = ? LIMIT 1");
		for (const auto& [spelling, tracks] : it->second)
			for (const int64_t track : tracks) {
				names.bind(1, track).bind(2, id);
				if (names.step()) {
					own[spelling].push_back(track);
					if (names.integer(0) != 0) own_there.insert(track);
				}
				names.reset();
			}
	}
	// What the files write: as it is kept beside a corrected track; else what is shown, unless that is a name
	// the listener's word brought into the list, of which nothing says how files write it.
	const std::string beside = key_before(kind, key);
	Statement row = db_.prepare("SELECT value FROM track_tags WHERE track = ? AND key = ?");
	std::string files = gone.before;
	for (auto it = own.begin(); it != own.end() && files.empty(); ++it)
		for (size_t i = 0; i < it->second.size() && files.empty(); ++i) {
			row.bind(1, it->second[i]).bind(2, beside);
			if (row.step()) files = row.text(0);
			row.reset();
		}
	bool known = !files.empty() || (own.count(shown) == 0 && gone.said.count(shown) == 0);
	if (files.empty()) files = shown;
	if (met) {
		if (const std::string text = kind == 0 ? spelt_by_texts(id, key, files) : std::string(); !text.empty()) {
			files = text;
			known = true;
		} else if (!known || std::any_of(met->tracks.begin(), met->tracks.end(), [](const auto& s) { return !s.second.empty(); })) {
			// The library keeps no text for the others (composers, players, genres, one of several artists): a
			// spelling must have been met on more than half of their tracks since the library was
			// opened, which is what tagging them anew comes to.
			Statement all = db_.prepare(kind == 0 ? "SELECT COUNT(DISTINCT c.track) FROM credits c JOIN tracks t ON t.id = c.track WHERE c.person = ? AND t.present = 1"
			                                      : "SELECT COUNT(DISTINCT g.track) FROM track_genres g JOIN tracks t ON t.id = g.track WHERE g.genre = ? AND t.present = 1");
			all.bind(1, id);
			size_t tracks = all.step() ? (size_t)all.integer(0) : 0;
			if (!known) tracks -= std::min(tracks, own_there.size());      // those whose files are heard
			for (const auto& [spelling, by] : met->tracks)
				if (by.size() > tracks / 2) files = spelling;
			known = known || tracks > 0;
		}
	}
	std::string best = files;
	if (own.count(shown)) {
		best = shown;                  // (two of the listener's own: the one that stands)
	} else if (!own.empty()) {
		best = std::max_element(own.begin(), own.end(), [](const auto& a, const auto& b) { return a.second.size() < b.second.size(); })->first;
	}
	if (best != shown) db_.prepare(kind == 0 ? "UPDATE people SET name = ? WHERE id = ?" : "UPDATE genres SET name = ? WHERE id = ?").bind(1, best).bind(2, id).run();
	if (!known) return;
	Statement drop = db_.prepare("DELETE FROM track_tags WHERE track = ? AND key = ?");
	Statement add = db_.prepare("INSERT INTO track_tags (track, key, value) VALUES (?, ?, ?)");
	for (const auto& [spelling, tracks] : own)
		for (const int64_t track : tracks) {
			row.bind(1, track).bind(2, beside);
			const bool there = row.step(), same = there && row.text(0) == files;
			row.reset();
			if (same) continue;
			if (there) drop.bind(1, track).bind(2, beside).run();
			add.bind(1, track).bind(2, beside).bind(3, files).run();
		}
}

void Library::settle_spellings() {
	std::optional<std::array<Said, 2>> said;
	for (int kind = 0; kind < 2; ++kind) {
		for (auto& [id, met] : respelt_[kind]) {
			if (!met.due) continue;
			met.due = false;
			Statement is = db_.prepare(kind == 0 ? "SELECT name, key FROM people WHERE id = ?" : "SELECT name, key FROM genres WHERE id = ?");
			is.bind(1, id);
			if (!is.step()) continue;                      // nobody names it any more
			const std::string shown = is.text(0), key = is.text(1);
			is.reset();
			if (!said) said = said_by_listener();
			settle_spelling(kind, id, shown, key, (*said)[(size_t)kind], {}, &met);
		}
	}
}

// A correction of names goes: what was kept beside the track because of it goes too, and which
// spelling is shown is settled when the change is done.
void Library::take_back(int64_t track, const std::string& field, const std::string& value, bool written) {
	if (field != "artist" && field != "albumartist" && field != "composer" && field != "genre") return;
	const int kind = field == "genre" ? 1 : 0;
	for (const std::string& name : names_in(value)) {
		const std::string key = fold(name);
		if (key.empty()) continue;
		const std::string beside = key_before(kind, key);
		Statement row = db_.prepare("SELECT value FROM track_tags WHERE track = ? AND key = ?");
		row.bind(1, track).bind(2, beside);
		const std::string before = row.step() ? row.text(0) : std::string();
		row.reset();
		if (!before.empty()) db_.prepare("DELETE FROM track_tags WHERE track = ? AND key = ?").bind(1, track).bind(2, beside).run();
		if (written) continue;
		TakenBack& gone = taken_back_[kind][key];
		if (gone.before.empty()) gone.before = before;
		gone.said.insert(name);
	}
}

void Library::settle_taken_back() {
	if (taken_back_[0].empty() && taken_back_[1].empty()) return;
	const std::array<Said, 2> said = said_by_listener();
	for (int kind = 0; kind < 2; ++kind) {
		Statement is = db_.prepare(kind == 0 ? "SELECT id, name FROM people WHERE key = ?" : "SELECT id, name FROM genres WHERE key = ?");
		for (const auto& [key, gone] : taken_back_[kind]) {
			is.bind(1, key);
			const int64_t id = is.step() ? is.integer(0) : 0;
			const std::string shown = id != 0 ? is.text(1) : std::string();
			is.reset();
			if (id != 0) settle_spelling(kind, id, shown, key, said[(size_t)kind], gone, nullptr);
		}
		taken_back_[kind].clear();
	}
}

void Library::look_at_corrections() {
	const std::array<Said, 2> said = said_by_listener();
	for (int kind = 0; kind < 2; ++kind) {
		Statement is = db_.prepare(kind == 0 ? "SELECT id, name FROM people WHERE key = ?" : "SELECT id, name FROM genres WHERE key = ?");
		for (const auto& [key, spellings] : said[(size_t)kind]) {
			is.bind(1, key);
			if (is.step() && !spellings.count(is.text(1))) respelt_[kind][is.integer(0)].due = true;
			is.reset();
		}
	}
	Statement albums = db_.prepare("SELECT DISTINCT a.id, a.title, e.value FROM track_edits e JOIN tracks t ON t.id = e.track JOIN albums a ON a.id = t.album WHERE e.field = 'album'");
	while (albums.step()) {
		const std::string shown = albums.text(1);
		int disc = 0;
		if (const std::string said_so = without_disc_suffix(albums.text(2), disc); said_so != shown && fold(said_so) == fold(shown)) touched_albums_.insert(albums.integer(0));
	}
}

void Library::store(int64_t root, const std::string& path_in_root, const FileRecord& record) {
	Together change(*this);
	std::string folder, name;
	split_path(path_in_root, folder, name);
	int64_t file = 0;
	{
		Statement find = db_.prepare("SELECT id FROM files WHERE root = ? AND path = ?");
		find.bind(1, root).bind(2, path_in_root);
		if (find.step()) file = find.integer(0);
	}
	const std::string print = fingerprint(record);
	if (file == 0) {
		Statement add = db_.prepare("INSERT INTO files (root, path, folder, name, size, mtime, added, problem, has_picture, fingerprint, signature, came) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
		add.bind(1, root).bind(2, path_in_root).bind(3, folder).bind(4, name).bind(5, record.size).bind(6, record.mtime).bind(7, now());
		add.bind_or_null(8, record.problem).bind(9, record.has_picture ? 1 : 0).bind_or_null(10, print).bind_or_null(11, record.signature).bind(12, scan_).run();
		file = db_.last_id();
	} else {
		// (Of one that cannot be read now, and could before, the tracks are kept, see below: and with them what their recording is known
		// again by, wherever it turns up. The size that belongs to a signature of the fourth kind goes behind it.)
		static const char* const kKeeps = "CASE WHEN ?8 AND EXISTS (SELECT 1 FROM tracks WHERE file = files.id) THEN ";
		Statement update = db_.prepare(std::string("UPDATE files SET size = ?1, mtime = ?2, problem = ?3, has_picture = ?4, fingerprint = ") + kKeeps + "fingerprint ELSE ?5 END, signature = " + kKeeps +
		                               "CASE WHEN signature LIKE 's4:%' AND signature NOT LIKE '%@%' THEN signature || '@' || size ELSE signature END ELSE ?6 END, missing_since = NULL, again = 0 WHERE id = ?7");
		update.bind(1, record.size).bind(2, record.mtime).bind_or_null(3, record.problem).bind(4, record.has_picture ? 1 : 0).bind_or_null(5, print);
		update.bind_or_null(6, record.signature).bind(7, file).bind(8, !record.problem.empty() && record.tracks.empty() ? 1 : 0).run();
	}
	// The tracks the file had so far: those that are still there keep their identity.
	std::map<std::pair<int, int>, int64_t> had;
	{
		Statement tracks = db_.prepare("SELECT subtrack, area, id FROM tracks WHERE file = ?");
		tracks.bind(1, file);
		while (tracks.step()) had[{(int)tracks.integer(0), (int)tracks.integer(1)}] = tracks.integer(2);
	}
	for (const TrackRecord& t : record.tracks) {
		const auto old = had.find({t.subtrack, t.area});
		write_track(file, root, folder, name, old == had.end() ? 0 : old->second, t);
		if (old != had.end()) had.erase(old);
	}
	if (!record.problem.empty() && record.tracks.empty() && !had.empty()) {
		// It could not be read this time (the drive stumbled, the reader took too long, the file
		// was half written), where it could before. What the library knows of its tracks is
		// kept, out of sight like the tracks of a file that is away, and is there again with
		// ratings, counts and corrections when the file can be read: losing those to one bad
		// moment would be the worse mistake.
		Statement albums = db_.prepare("SELECT DISTINCT album FROM tracks WHERE file = ? AND album IS NOT NULL");
		albums.bind(1, file);
		while (albums.step()) touched_albums_.insert(albums.integer(0));
		albums.reset();
		db_.prepare("UPDATE tracks SET present = 0, aside = 1 WHERE file = ?").bind(1, file).run();
		had.clear();
	}
	for (const auto& [which, id] : had) set_aside(id);
	change.done();
}

// Tracks the file does not hold now (an album in one file whose cue sheet is away, or has come).
// One the listener rated, played, corrected or wrote about waits out of sight until the file holds
// it again, or is forgotten itself; the others are made again as they were.
namespace {
// Of a row of tracks: nothing of the listener's is on it.
const char* const kNothingSaid =
	"tracks.rating IS NULL AND tracks.play_count = 0 AND tracks.skip_count = 0 AND tracks.last_played IS NULL"
	" AND NOT EXISTS (SELECT 1 FROM notes x WHERE x.track = tracks.id) AND NOT EXISTS (SELECT 1 FROM track_edits x WHERE x.track = tracks.id)"
	" AND NOT EXISTS (SELECT 1 FROM playlist_items x WHERE x.track = tracks.id) AND NOT EXISTS (SELECT 1 FROM listens x WHERE x.track = tracks.id)"
	" AND NOT EXISTS (SELECT 1 FROM left_off x WHERE x.track = tracks.id) AND NOT EXISTS (SELECT 1 FROM editions x WHERE x.track = tracks.id)"
	" AND NOT EXISTS (SELECT 1 FROM imported x WHERE x.track = tracks.id)";
}  // namespace

bool Library::said_something(int64_t file) {
	Statement s = db_.prepare(std::string("SELECT 1 FROM tracks WHERE file = ? AND NOT (") + kNothingSaid + ") LIMIT 1");
	s.bind(1, file);
	return s.step();
}

void Library::set_aside(int64_t id) {
	Statement album = db_.prepare("SELECT album FROM tracks WHERE id = ? AND album IS NOT NULL");
	album.bind(1, id);
	if (album.step()) touched_albums_.insert(album.integer(0));
	album.reset();
	db_.prepare("UPDATE tracks SET present = 0, aside = 1 WHERE id = ?").bind(1, id).run();
	db_.prepare(std::string("DELETE FROM tracks WHERE id = ? AND ") + kNothingSaid).bind(1, id).run();
}

bool means_various_artists(const std::string& name) {
	static const char* const names[] = {"various", "various artists", "various artist", "va", "v a", "aa vv", "varios", "varios artistas", "divers", "artistes divers",
	                                    "verschiedene", "verschiedene interpreten", "diverse", "diverse interpreten", "vari", "artisti vari", "razni", "razni izvodaci",
	                                    "razni izvodjaci"};
	const std::string folded = fold(name);
	return std::any_of(std::begin(names), std::end(names), [&](const char* n) { return folded == n; });
}

void Library::write_track(int64_t file, int64_t, const std::string& folder, const std::string& file_name, int64_t id, const TrackRecord& record) {
	relink_due_ = true;
	Tags tags = record.tags;
	// What the tags do not say, the folder's and the file's name may (see guess.h).
	int guessed = fill_from_path(folder.empty() ? file_name : folder + "/" + file_name, record.subtrack >= 0, tags);
	// And what the listener says goes over both.
	std::set<std::string> corrected;
	if (id != 0) corrected = apply_corrections(id, tags, guessed);
	// However a file says "various artists", it is the one entry in the list of artists.
	if ((tags.album_artists.size() == 1 && means_various_artists(tags.album_artists[0])) || (tags.album_artists.empty() && means_various_artists(tags.album_artist))) {
		tags.album_artists = {"Various Artists"};
		tags.album_artist.clear();
		tags.album_artist_sort.clear();
		tags.compilation = true;
	}
	const Tags& t = tags;
	std::string title = t.title;
	if (title.empty()) title = record.subtrack >= 0 ? "Track " + std::to_string(record.subtrack + 1) : stem_of(file_name);
	int disc_from_title = 0;
	std::string disc_name_from_title;
	const std::string album_title = without_disc_suffix(t.album, disc_from_title, &disc_name_from_title);
	const int disc = t.disc > 0 ? t.disc : disc_from_title;
	const std::string& disc_subtitle = !t.disc_subtitle.empty() ? t.disc_subtitle : disc_name_from_title;
	const std::string artist = t.artist_text(), album_artist = t.album_artist_text();

	if (id == 0) {
		id = next_number("track");
		Statement add = db_.prepare("INSERT INTO tracks (id, file, subtrack, area, title, sort, added) VALUES (?, ?, ?, ?, ?, ?, ?)");
		add.bind(1, id).bind(2, file).bind(3, record.subtrack).bind(4, record.area).bind(5, title).bind(6, "").bind(7, now()).run();
	}
	Statement set = db_.prepare(
		"UPDATE tracks SET alternate = ?1, present = 1, aside = 0, title = ?2, sort = ?3, subtitle = ?4, artist = ?5, artist_sort = ?6, album_title = ?7, album_sort = ?8,"
		" album_artist = ?9, album_artist_sort = ?10, mb_album_id = ?11, mb_release_group_id = ?12, label = ?13, catalog_number = ?14, compilation = ?15,"
		" disc = ?16, disc_total = ?17, disc_subtitle = ?18, track = ?19, track_total = ?20, date = ?21, original_date = ?22, year = ?23, work = ?24,"
		" movement = ?25, movement_number = ?26, movement_total = ?27, comment = ?28, lyrics = ?29, isrc = ?30, mb_recording_id = ?31, mb_track_id = ?32,"
		" seconds = ?33, format = ?34, rate = ?35, channels = ?36, bits = ?37, kbps = ?38, lossless = ?39, track_gain = ?40, track_peak = ?41,"
		" album_gain = ?42, album_peak = ?43, guessed = ?45, part_from = ?46, part_to = ?47 WHERE id = ?44");
	set.bind(1, record.alternate ? 1 : 0).bind(2, title).bind(3, sort_key(t.title_sort.empty() ? title : t.title_sort)).bind_or_null(4, t.subtitle);
	set.bind_or_null(5, artist).bind_or_null(6, artist.empty() ? std::string() : sort_key(t.artist_sort.empty() ? artist : t.artist_sort));
	set.bind_or_null(7, album_title).bind_or_null(8, t.album_sort).bind_or_null(9, album_artist).bind_or_null(10, t.album_artist_sort);
	set.bind_or_null(11, t.mb_album_id).bind_or_null(12, t.mb_release_group_id).bind_or_null(13, t.label).bind_or_null(14, t.catalog_number);
	set.bind(15, t.compilation ? 1 : 0).bind(16, disc).bind(17, t.disc_total).bind_or_null(18, disc_subtitle).bind(19, t.track).bind(20, t.track_total);
	set.bind_or_null(21, t.date).bind_or_null(22, t.original_date).bind(23, t.year()).bind_or_null(24, t.work).bind_or_null(25, t.movement);
	set.bind(26, t.movement_number).bind(27, t.movement_total).bind_or_null(28, t.comment).bind_or_null(29, t.lyrics).bind_or_null(30, record.isrc);
	set.bind_or_null(31, t.mb_recording_id).bind_or_null(32, t.mb_track_id).bind(33, record.audio.seconds).bind_or_null(34, record.audio.format);
	set.bind(35, record.audio.rate).bind(36, record.audio.channels).bind(37, record.audio.bits).bind(38, record.audio.kbps).bind(39, record.audio.lossless ? 1 : 0);
	if (t.track_gain.known) set.bind(40, t.track_gain.db);
	else set.bind_null(40);
	if (t.track_gain.peak > 0) set.bind(41, t.track_gain.peak);
	else set.bind_null(41);
	if (t.album_gain.known) set.bind(42, t.album_gain.db);
	else set.bind_null(42);
	if (t.album_gain.peak > 0) set.bind(43, t.album_gain.peak);
	else set.bind_null(43);
	set.bind(44, id).bind(45, guessed).bind(46, record.from).bind(47, record.to).run();

	// A rating in the file: taken when it is other than at the last reading. Never read before
	// (a library from before this was read): it only fills a track that has none here.
	{
		Statement was = db_.prepare("SELECT COALESCE(file_rating, -1), COALESCE(rating, 0) FROM tracks WHERE id = ?");
		was.bind(1, id);
		was.step();
		const int before = (int)was.integer(0), here = (int)was.integer(1), in_file = std::clamp(t.rating, 0, 10);
		was.reset();
		if (in_file != before) {
			int rating = here;
			if (before < 0) rating = here > 0 ? here : in_file;
			// Half a star of the listener's, noted as written into a file that keeps whole ones only (up to
			// 0.6.3 what was asked for was noted, not what the file says): the file's next whole one is that half.
			else if (before % 2 == 1 && here == before && in_file == before + 1) rating = here;
			else if (in_file > 0) rating = in_file;
			else if (here == before) rating = 0;            // taken out of the file, and not changed here since
			db_.prepare("UPDATE tracks SET file_rating = ?, rating = ? WHERE id = ?").bind(1, (int64_t)in_file).bind_or_null(2, (int64_t)rating).bind(3, id).run();
		}
	}

	// Who is credited, in which role.
	db_.prepare("DELETE FROM credits WHERE track = ?").bind(1, id).run();
	Statement credit = db_.prepare("INSERT INTO credits (track, person, role, part, position) VALUES (?, ?, ?, ?, ?)");
	const auto credit_all = [&](const std::vector<std::string>& names, Role role, const std::string& sort_name, const char* field = "") {
		int position = 0;
		for (const std::string& name : names) {
			// A sort name in the file belongs to the artist only where there is one artist.
			const int64_t person = person_id(name, names.size() == 1 ? sort_name : std::string(), id, corrected.count(field) != 0);
			if (person) credit.bind(1, id).bind(2, person).bind(3, (int)role).bind_null(4).bind(5, position++).run();
		}
	};
	credit_all(t.artists, Role::Artist, t.artist_sort, "artist");
	credit_all(t.album_artists, Role::AlbumArtist, t.album_artist_sort, "albumartist");
	credit_all(t.composers, Role::Composer, {}, "composer");
	credit_all(t.conductors, Role::Conductor, {});
	credit_all(t.lyricists, Role::Lyricist, {});
	int position = 0;
	for (const auto& [who, part] : t.performers) {
		const int64_t person = person_id(who, {}, id);
		if (person) credit.bind(1, id).bind(2, person).bind(3, (int)Role::Performer).bind_or_null(4, part).bind(5, position++).run();
	}
	// A track outside any album stands under its own artists in the list of album artists.
	if (album_title.empty() && t.album_artists.empty()) credit_all(t.artists, Role::AlbumArtist, t.artist_sort, "artist");

	db_.prepare("DELETE FROM track_genres WHERE track = ?").bind(1, id).run();
	Statement genre = db_.prepare("INSERT INTO track_genres (track, genre, position) VALUES (?, ?, ?)");
	position = 0;
	for (const std::string& name : t.genres) {
		const int64_t g = genre_id(name, id, corrected.count("genre") != 0);
		if (g) genre.bind(1, id).bind(2, g).bind(3, position++).run();
	}

	// (Not what Arietta keeps there beside a correction: see "How a name is spelt in the lists".)
	db_.prepare("DELETE FROM track_tags WHERE track = ? AND substr(key, 1, 1) <> ?").bind(1, id).bind(2, std::string(1, kOwnTag)).run();
	Statement tag = db_.prepare("INSERT INTO track_tags (track, key, value) VALUES (?, ?, ?)");
	for (const auto& [key, value] : t.other)
		if (!key.starts_with(kOwnTag)) tag.bind(1, id).bind(2, key).bind(3, value).run();

	// The words to find the track by.
	std::string people = joined(t.artists) + " " + artist + " " + joined(t.album_artists) + " " + album_artist;
	std::vector<std::string> players;
	for (const auto& [who, part] : t.performers) players.push_back(who);
	words_due_[id] = {indexed(title + " " + t.subtitle), indexed(people), indexed(album_title), indexed(joined(t.composers)), indexed(joined(t.genres)),
	                  more_words(t.work, t.movement, t.conductors, t.lyricists, t.label, file_name, players)};

	assign_album(id);
}

void Library::assign_album(int64_t track) {
	Statement facts = db_.prepare(
		"SELECT t.album_title, t.album_artist, t.mb_album_id, f.root, f.folder, t.album FROM tracks t JOIN files f ON f.id = t.file WHERE t.id = ?");
	facts.bind(1, track);
	if (!facts.step()) return;
	const std::string title = facts.text(0), artist = facts.text(1), mb = facts.text(2), folder = facts.text(4);
	const int64_t root = facts.integer(3), old = facts.is_null(5) ? 0 : facts.integer(5);
	facts.reset();
	int64_t album = 0;
	if (!title.empty()) {
		const std::string place = std::to_string(root) + "/" + album_folder(folder) + "\x1f" + fold(title);
		const std::string key = place + "\x1f" + fold(artist) + "\x1f" + mb;
		// A file that does not say which edition it is (no MusicBrainz id) stays with the edition of
		// the same name, folder and artist it was joined to (finish_changes), when it is read again.
		bool stays = false;
		if (mb.empty() && old != 0) {
			Statement was = db_.prepare("SELECT key FROM albums WHERE id = ?");
			was.bind(1, old);
			stays = was.step() && was.text(0).starts_with(key);
		}
		Statement find = db_.prepare("SELECT id FROM albums WHERE key = ?");
		find.bind(1, key);
		if (stays) {
			album = old;
		} else if (find.step()) {
			album = find.integer(0);
		} else {
			// An album that is called something else now (tagged anew, or put right by the
			// listener) has not just arrived: it is as old in the library as it was.
			int64_t since = now();
			if (old != 0) {
				Statement was = db_.prepare("SELECT added FROM albums WHERE id = ?");
				was.bind(1, old);
				if (was.step()) since = was.integer(0);
			}
			album = next_number("album");
			Statement add = db_.prepare("INSERT INTO albums (id, key, place, names_artist, title, sort, added) VALUES (?, ?, ?, ?, ?, ?, ?)");
			add.bind(1, album).bind(2, key).bind(3, place).bind(4, fold(artist).empty() && mb.empty() ? 0 : 1).bind(5, title).bind(6, sort_key(title)).bind(7, since).run();
		}
	}
	if (album != old) {
		Statement set = db_.prepare("UPDATE tracks SET album = ? WHERE id = ?");
		if (album) set.bind(1, album);
		else set.bind_null(1);
		set.bind(2, track).run();
	}
	if (old) touched_albums_.insert(old);
	if (album) touched_albums_.insert(album);
}

// Which disc of a set its tracks are on, where their tags do not say it and the names of their folders
// or files do: without it a set in "CD1" and "CD2" was played as 1, 1, 2, 2. Only where those tell
// two discs of this very album apart: "Box/CD07" may hold an album of its own title, which has
// no seventh disc. A number taken so is marked (GuessedDisc), with what the tags say beside it, and worked
// out anew each time the album is put together: so it follows the files wherever they are moved, which
// are not read again for that. What the listener says stays.
static void discs_from_places(Db& db, int64_t album) {
	{
		Statement unsaid = db.prepare("SELECT 1 FROM tracks WHERE album = ?1 AND aside = 0 AND (disc = 0 OR (guessed & ?2) <> 0) LIMIT 1");
		unsaid.bind(1, album).bind(2, GuessedDisc);
		if (!unsaid.step()) return;
	}
	struct Placed {
		int64_t track;
		int disc;                      // as it is
		int64_t guessed;
		bool corrected, there;
		int by_folder, by_name;
		bool from_place() const { return (guessed & GuessedDisc) != 0; }
		int said() const { return from_place() ? (int)(guessed >> kTagsDisc) : disc; }
	};
	std::vector<Placed> all;
	bool any_there = false;
	{
		std::string last;              // the folder looked at last, and its disc
		int of_last = 0;
		Statement tracks = db.prepare("SELECT t.id, t.disc, t.guessed, EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id AND e.field = 'disc'), t.present, t.track,"
		                              " EXISTS (SELECT 1 FROM track_edits e WHERE e.track = t.id AND e.field = 'track'), t.subtrack, f.folder, f.name"
		                              " FROM tracks t JOIN files f ON f.id = t.file WHERE t.album = ?1 AND t.aside = 0");
		tracks.bind(1, album);
		while (tracks.step()) {
			if (const std::string folder = tracks.text(8); folder != last) of_last = disc_from_folder(last = folder);
			// The number in a file's name is compared with what the file says, not with the listener's word.
			const int number = tracks.integer(6) != 0 ? 0 : (int)tracks.integer(5);
			all.push_back({tracks.integer(0), (int)tracks.integer(1), tracks.integer(2), tracks.integer(3) != 0, tracks.integer(4) != 0, of_last,
			               of_last != 0 ? of_last : disc_from_name(tracks.text(9), tracks.integer(7) >= 0, number)});
			any_there = any_there || all.back().there;
		}
	}
	// Files that are gone decide nothing where others are there.
	const auto counts = [&](const Placed& p) { return p.there || !any_there; };
	// The files' names only where they tell it of every track that does not say it: the others would be
	// played before the first disc.
	const bool named = std::none_of(all.begin(), all.end(), [&](const Placed& p) { return counts(p) && !p.corrected && p.said() == 0 && p.by_name == 0; });
	const auto place = [&](const Placed& p) { return named ? p.by_name : p.by_folder; };
	std::set<int> discs;
	bool unsaid = false, every = true, against = false;
	for (const Placed& p : all) {
		if (!counts(p)) continue;
		discs.insert(place(p));
		if (p.corrected) continue;
		unsaid = unsaid || p.said() == 0;
		every = every && place(p) != 0;
		against = against || (p.said() != 0 && place(p) != 0 && p.said() != place(p));
	}
	// Tags that name some of the discs and another than the place does (a second disc that was ripped by itself,
	// "1 of 1", beside a first without a number): the places tell all of them, or nothing does.
	const bool take = unsaid && discs.size() > 1 && (!against || every);
	Statement set = db.prepare("UPDATE tracks SET disc = ?, guessed = ? WHERE id = ?");
	for (const Placed& p : all) {
		if (p.corrected) continue;
		const bool from_place = take && place(p) != 0 && (p.said() == 0 || against);
		const int disc = from_place ? place(p) : p.said();
		const int64_t guessed = (p.guessed & GuessedNames) | (from_place ? GuessedDisc | (int64_t)p.said() << kTagsDisc : 0);
		if (disc != p.disc || guessed != p.guessed) set.bind(1, disc).bind(2, guessed).bind(3, p.track).run();
	}
}

void Library::look_at_disc_folders() {
	// By the index of the folders, which is all this needs of the files.
	std::vector<std::pair<int64_t, std::string>> folders;
	Statement all = db_.prepare("SELECT DISTINCT root, folder FROM files");
	while (all.step())
		if (const std::string folder = all.text(1); disc_from_folder(folder) != 0) folders.emplace_back(all.integer(0), folder);
	std::map<int64_t, std::string> unsaid;                 // an album with such tracks, and one of the folders
	// One track of each tells it for the folder: this is asked after every scan, of every such folder.
	Statement in = db_.prepare("SELECT t.album, t.disc FROM files f JOIN tracks t ON t.file = f.id WHERE f.root = ? AND f.folder = ? AND t.album IS NOT NULL LIMIT 1");
	for (const auto& [root, folder] : folders) {
		in.bind(1, root).bind(2, folder);
		if (in.step() && in.integer(1) == 0) unsaid[in.integer(0)] = folder;
		in.reset();
	}
	Statement elsewhere = db_.prepare("SELECT 1 FROM tracks t JOIN files f ON f.id = t.file WHERE t.album = ? AND f.folder <> ? LIMIT 1");
	for (const auto& [album, folder] : unsaid) {
		elsewhere.bind(1, album).bind(2, folder);
		if (elsewhere.step()) touched_albums_.insert(album);
		elsewhere.reset();
	}
}

// An album's title in one spelling: its tracks are told apart from other albums' with capitals and accents aside
// (assign_album), so a title put right in nothing else comes to the same album. As the listener writes it;
// else as most of its tracks do, those that are gone only where none is there. Where as many write it
// otherwise, it stays as it is.
std::string Library::album_title(int64_t album) {
	Statement is = db_.prepare("SELECT title FROM albums WHERE id = ?");
	is.bind(1, album);
	const std::string shown = is.step() ? is.text(0) : std::string();
	is.reset();
	std::map<std::string, int64_t> own;
	Statement said = db_.prepare("SELECT e.value, COUNT(*) FROM tracks t JOIN track_edits e ON e.track = t.id AND e.field = 'album' WHERE t.album = ? GROUP BY e.value");
	said.bind(1, album);
	while (said.step()) {
		int disc = 0;
		if (const std::string title = without_disc_suffix(said.text(0), disc); fold(title) == fold(shown)) own[title] += said.integer(1);
	}
	if (own.count(shown)) return shown;
	if (!own.empty()) return std::max_element(own.begin(), own.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
	Statement written = db_.prepare("SELECT COALESCE(album_title, ?2) AS written FROM tracks WHERE album = ?1 GROUP BY written"
	                                " ORDER BY SUM(present) DESC, CASE WHEN SUM(present) = 0 THEN COUNT(*) END DESC, written = ?2 DESC, written LIMIT 1");
	written.bind(1, album).bind(2, shown);
	return written.step() ? written.text(0) : shown;
}

void Library::refresh_album(int64_t album) {
	{
		Statement any = db_.prepare("SELECT 1 FROM tracks WHERE album = ? LIMIT 1");
		any.bind(1, album);
		if (!any.step()) {
			any.reset();
			db_.prepare("DELETE FROM albums WHERE id = ?").bind(1, album).run();
			return;
		}
		any = db_.prepare("SELECT 1 FROM tracks WHERE album = ? AND aside = 0 LIMIT 1");
		any.bind(1, album);
		if (!any.step()) {
			// All of its tracks wait for their files to hold them again (store): nothing to show, and
			// nothing to put it together from.
			any.reset();
			db_.prepare("UPDATE albums SET tracks = 0, seconds = 0 WHERE id = ?").bind(1, album).run();
			return;
		}
	}
	discs_from_places(db_, album);
	// Counted are the tracks that are there, each piece of music once.
	Statement count = db_.prepare("SELECT COUNT(*), TOTAL(seconds), MAX(disc), MAX(disc_total), MAX(compilation) FROM tracks WHERE album = ? AND present = 1 AND alternate = 0");
	count.bind(1, album);
	count.step();
	const int64_t tracks = count.integer(0);
	const double seconds = count.real(1);
	const int64_t discs = std::max<int64_t>({count.integer(2), count.integer(3), tracks > 0 ? 1 : 0});
	bool compilation = count.integer(4) != 0;
	count.reset();

	// The most frequent value among the album's tracks.
	const auto usual = [&](const char* column) {
		const std::string sql = std::string("SELECT ") + column + " FROM tracks WHERE album = ? AND aside = 0 AND " + column + " IS NOT NULL GROUP BY " + column +
		                        " ORDER BY COUNT(*) DESC, " + column + " LIMIT 1";
		Statement s = db_.prepare(sql.c_str());
		s.bind(1, album);
		return s.step() ? s.text(0) : std::string();
	};
	std::string artist = usual("album_artist"), artist_sort = usual("album_artist_sort");
	const bool own_artist = !artist.empty();
	std::string shared_artist;
	if (!own_artist) {
		// No album artist in the tags: the artist all tracks share, or various artists.
		Statement artists = db_.prepare("SELECT COUNT(DISTINCT COALESCE(artist, '')), MIN(artist), MIN(artist_sort) FROM tracks WHERE album = ? AND aside = 0");
		artists.bind(1, album);
		artists.step();
		const bool nobody = artists.integer(0) == 1 && artists.is_null(1);       // no track names any artist
		if (artists.integer(0) == 1 && !artists.is_null(1)) {
			shared_artist = artists.text(1);
			artist = shared_artist;
			artist_sort = artists.text(2);
		} else if (!nobody) {
			artist = "Various Artists";
			artist_sort.clear();
			compilation = true;
		}
		artists.reset();
		// The list of album artists follows: the shared artists, or the one entry for all such albums.
		db_.prepare("DELETE FROM credits WHERE role = 2 AND track IN (SELECT id FROM tracks WHERE album = ?)").bind(1, album).run();
		if (!shared_artist.empty()) {
			db_.prepare("INSERT INTO credits (track, person, role, part, position) SELECT c.track, c.person, 2, NULL, c.position FROM credits c"
			            " WHERE c.role = 1 AND c.track IN (SELECT id FROM tracks WHERE album = ?)").bind(1, album).run();
		} else if (!nobody) {
			const int64_t various = person_id("Various Artists", {});
			db_.prepare("INSERT INTO credits (track, person, role, part, position) SELECT id, ?, 2, NULL, 0 FROM tracks WHERE album = ?").bind(1, various).bind(2, album).run();
		}
	} else {
		// Tracks that do not say who the album is by (they came to it through its folder and title)
		// stand under the album's artists like the others.
		db_.prepare("DELETE FROM credits WHERE role = 2 AND track IN (SELECT id FROM tracks WHERE album = ? AND album_artist IS NULL)").bind(1, album).run();
		Statement told = db_.prepare("SELECT id FROM tracks WHERE album = ? AND album_artist IS NOT NULL ORDER BY disc, track LIMIT 1");
		told.bind(1, album);
		if (told.step()) {
			const int64_t from = told.integer(0);
			told.reset();
			db_.prepare("INSERT INTO credits (track, person, role, part, position) SELECT t.id, c.person, 2, NULL, c.position FROM tracks t JOIN credits c ON c.track = ?1 AND c.role = 2"
			            " WHERE t.album = ?2 AND t.album_artist IS NULL").bind(1, from).bind(2, album).run();
		}
	}
	const std::string date = usual("date"), original = usual("original_date"), sort = usual("album_sort");
	int year = 0;
	{
		Tags probe;
		probe.date = date;
		year = probe.year();
	}

	// One name for the quality if all tracks have the same, otherwise the kind of file, otherwise "mixed".
	std::string format;
	{
		Statement kinds = db_.prepare("SELECT COUNT(DISTINCT format || '/' || rate || '/' || bits), COUNT(DISTINCT format), MIN(format), MIN(rate), MIN(bits), MIN(lossless)"
		                              " FROM tracks WHERE album = ? AND present = 1 AND alternate = 0");
		kinds.bind(1, album);
		kinds.step();
		if (kinds.integer(0) == 1) format = format_label(kinds.text(2), (int)kinds.integer(3), (int)kinds.integer(4), 0, kinds.integer(5) != 0);
		else if (kinds.integer(1) == 1) format = kinds.text(2);
		else if (kinds.integer(1) > 1) format = "mixed";
		kinds.reset();
	}
	Statement widest = db_.prepare("SELECT COALESCE(MAX(channels), 0) FROM tracks WHERE album = ? AND present = 1");
	widest.bind(1, album);
	widest.step();
	const int64_t channels = widest.integer(0);
	widest.reset();

	const std::string title = album_title(album);
	Statement set = db_.prepare("UPDATE albums SET title = ?17, sort = ?1, artist = ?2, artist_sort = ?3, search = ?4, date = ?5, original_date = ?6, year = ?7, label = ?8, catalog_number = ?9,"
	                            " compilation = ?10, discs = ?11, tracks = ?12, seconds = ?13, format = ?14, channels = ?15 WHERE id = ?16");
	set.bind(1, sort_key(sort.empty() ? title : sort)).bind(2, artist).bind(3, sort_key(artist_sort.empty() ? artist : artist_sort));
	set.bind(4, fold(title + " " + artist)).bind_or_null(5, date).bind_or_null(6, original).bind(7, year).bind_or_null(8, usual("label"));
	set.bind_or_null(9, usual("catalog_number")).bind(10, compilation ? 1 : 0).bind(11, discs).bind(12, tracks).bind(13, seconds).bind_or_null(14, format);
	set.bind(15, channels).bind(16, album).bind(17, title).run();
}

bool Library::called_otherwise_at(int64_t file, const std::string& path_in_root) {
	Statement of = db_.prepare("SELECT f.path, f.name, t.subtrack, t.title, t.guessed <> 0 OR t.artist IS NULL OR t.album_title IS NULL OR t.track = 0"
	                           " FROM tracks t JOIN files f ON f.id = t.file WHERE t.file = ? AND t.aside = 0");
	of.bind(1, file);
	std::string folder, name;
	split_path(path_in_root, folder, name);
	while (of.step()) {
		const std::string was = stem_of(of.text(1));
		if (of.integer(2) < 0 && of.text(3) == was && was != stem_of(name)) return true;      // (the title of a file that has none: write_track)
		if (of.integer(4) != 0 && !(guess_from_path(of.text(0), of.integer(2) >= 0) == guess_from_path(path_in_root, of.integer(2) >= 0))) return true;
	}
	return false;
}

void Library::move_file(int64_t file, int64_t root, const std::string& path_in_root) {
	Together change(*this);
	std::string folder, name;
	split_path(path_in_root, folder, name);
	Statement had = db_.prepare("SELECT name FROM files WHERE id = ?");
	had.bind(1, file);
	const bool renamed = had.step() && stem_of(had.text(0)) != stem_of(name);
	had.reset();
	db_.prepare("UPDATE files SET root = ?, path = ?, folder = ?, name = ?, missing_since = NULL WHERE id = ?")
		.bind(1, root).bind(2, path_in_root).bind(3, folder).bind(4, name).bind(5, file).run();
	db_.prepare("UPDATE tracks SET present = 1 WHERE file = ? AND aside = 0").bind(1, file).run();
	relink_due_ = true;
	// Playlist entries note where their file is, for the day the library loses the track.
	db_.prepare("UPDATE playlist_items SET path = (SELECT (CASE WHEN r.path = '/' THEN '' ELSE r.path END) || '/' || ?2 FROM roots r WHERE r.id = ?3)"
	            " WHERE track IN (SELECT id FROM tracks WHERE file = ?1)")
		.bind(1, file).bind(2, path_in_root).bind(3, root).run();
	std::vector<int64_t> tracks;
	Statement all = db_.prepare("SELECT id FROM tracks WHERE file = ?");
	all.bind(1, file);
	while (all.step()) tracks.push_back(all.integer(0));
	for (const int64_t track : tracks) assign_album(track);
	if (renamed) find_by_name(tracks, name);
	mark_as_it_was(file);
	change.done();
}

namespace {
constexpr std::string_view kDisplaced = ".gone-";
}

std::string Library::place_before(const std::string& path) {
	if (!path.starts_with(kDisplaced)) return path;
	const size_t end = path.find_first_not_of("0123456789", kDisplaced.size());
	return end == std::string::npos || end == kDisplaced.size() || path[end] != '/' ? path : path.substr(end + 1);
}

void Library::rearrange_files(const std::vector<Place>& places, const std::vector<int64_t>& displaced) {
	Together change(*this);
	for (const int64_t file : displaced) {
		// (Its folder stays: by that one is asked whether it may only be away with its disk. And so does the path in a
		// playlist, which is shown and written as it was.)
		db_.prepare("UPDATE files SET path = ?2 || id || '/' || path WHERE id = ?1").bind(1, file).bind(2, std::string(kDisplaced)).run();
		mark_missing(file);
	}
	for (const Place& p : places) db_.prepare("UPDATE files SET path = char(1) || id, again = 1 WHERE id = ?").bind(1, p.file).run();
	for (const Place& p : places) {
		move_file(p.file, p.root, p.path);
		db_.prepare("UPDATE files SET again = 1 WHERE id = ?").bind(1, p.file).run();
	}
	change.done();
}

// A track is found by its file's name too: the words write_track keeps with that one.
void Library::find_by_name(const std::vector<int64_t>& tracks, const std::string& file_name) {
	Statement row = db_.prepare("SELECT COALESCE(work, ''), COALESCE(movement, ''), COALESCE(label, '') FROM tracks WHERE id = ?");
	for (const int64_t track : tracks) {
		row.bind(1, track);
		row.step();
		const std::string work = row.text(0), movement = row.text(1), label = row.text(2);
		row.reset();
		more_due_[track] = more_words(work, movement, people_of(track, Role::Conductor), people_of(track, Role::Lyricist), label, file_name, people_of(track, Role::Performer));
	}
}

void Library::mark_shut(int64_t root, const std::string& path_in_root, const std::string& problem) {
	// (One that was gone: something lies there again, and nobody can say whether it is that one. It is kept as if it had gone just now.)
	db_.prepare("UPDATE files SET problem = ?1, missing_since = CASE WHEN missing_since IS NULL THEN NULL ELSE ?4 END WHERE root = ?2 AND path = ?3")
		.bind(1, problem).bind(2, root).bind(3, path_in_root).bind(4, now()).run();
}

// (A file that was opened and could not be read has no track that is not aside.)
void Library::mark_as_it_was(int64_t file) {
	db_.prepare("UPDATE files SET problem = NULL WHERE id = ? AND problem IS NOT NULL AND EXISTS (SELECT 1 FROM tracks t WHERE t.file = files.id AND t.aside = 0)").bind(1, file).run();
}

void Library::mark_missing(int64_t file) {
	Together change(*this);
	db_.prepare("UPDATE files SET missing_since = ? WHERE id = ? AND missing_since IS NULL").bind(1, now()).bind(2, file).run();
	db_.prepare("UPDATE tracks SET present = 0 WHERE file = ?").bind(1, file).run();
	Statement albums = db_.prepare("SELECT DISTINCT album FROM tracks WHERE file = ? AND album IS NOT NULL");
	albums.bind(1, file);
	while (albums.step()) touched_albums_.insert(albums.integer(0));
	change.done();
}

void Library::mark_present(int64_t file) {
	Together change(*this);
	db_.prepare("UPDATE files SET missing_since = NULL WHERE id = ?").bind(1, file).run();
	mark_as_it_was(file);
	db_.prepare("UPDATE tracks SET present = 1 WHERE file = ? AND aside = 0").bind(1, file).run();
	relink_due_ = true;
	Statement albums = db_.prepare("SELECT DISTINCT album FROM tracks WHERE file = ? AND album IS NOT NULL");
	albums.bind(1, file);
	while (albums.step()) touched_albums_.insert(albums.integer(0));
	change.done();
}

std::vector<Library::FileThere> Library::files_like(const std::unordered_set<int64_t>& sizes, const std::unordered_set<std::string>& fingerprints, const std::unordered_set<std::string>& signatures) {
	std::vector<FileThere> out;
	const bool every = sizes.empty() && fingerprints.empty() && signatures.empty();
	Statement all = db_.prepare("SELECT size, COALESCE(fingerprint, ''), id, mtime, root, path, name, COALESCE(signature, ''), came, added, problem IS NOT NULL FROM files WHERE missing_since IS NULL");
	while (all.step()) {
		const bool sized = every || sizes.count(all.integer(0)) != 0;
		if (!sized && fingerprints.empty() && signatures.empty()) continue;
		std::string print = all.text(1);
		if (!sized && !fingerprints.count(print) && (signatures.empty() || !signatures.count(all.text(7)))) continue;
		out.push_back({all.integer(2), all.integer(0), all.integer(3), all.integer(4), all.text(5), all.text(6), std::move(print), all.text(7), all.integer(8), all.integer(9), all.integer(10) != 0});
	}
	return out;
}

namespace {

// The tracks of a gone file (?1) and those of the file that is there (?2) by the same part of it, and whether
// the listener said different things of the two. What they said of a rating is what differs from what
// the file says of it; and one that was written into the gone file after the copy was made is theirs as well: the
// copy's file has none, or is the older of the two.
const char* const kBothFiles =
	"SELECT o.id, COALESCE(n.id, 0), COALESCE(o.rating, 0) <> COALESCE(o.file_rating, 0)"
	" OR (COALESCE(o.rating, 0) <> 0 AND COALESCE(n.rating, 0) <> COALESCE(o.rating, 0) AND COALESCE(n.rating, 0) = COALESCE(n.file_rating, 0)"
	"  AND (COALESCE(n.rating, 0) = 0 OR (SELECT mtime FROM files WHERE id = ?1) > (SELECT mtime FROM files WHERE id = ?2))),"
	" (COALESCE(o.rating, 0) <> COALESCE(o.file_rating, 0) AND COALESCE(n.rating, 0) <> COALESCE(n.file_rating, 0) AND COALESCE(o.rating, 0) <> COALESCE(n.rating, 0))"
	" OR EXISTS (SELECT 1 FROM notes a JOIN notes b ON b.about = a.about AND b.text <> a.text WHERE a.track = o.id AND b.track = n.id)"
	" OR EXISTS (SELECT 1 FROM track_edits a JOIN track_edits b ON b.field = a.field AND b.value <> a.value WHERE a.track = o.id AND b.track = n.id)"
	" FROM tracks o LEFT JOIN tracks n ON n.file = ?2 AND n.subtrack = o.subtrack AND n.area = o.area WHERE o.file = ?1";

}  // namespace

bool Library::said_otherwise(int64_t gone, int64_t there) {
	Statement both = db_.prepare(kBothFiles);
	both.bind(1, gone).bind(2, there);
	while (both.step())
		if (both.integer(1) != 0 && both.integer(3) != 0) return true;
	return false;
}

namespace {
constexpr const char* kOfItsAlbum = "('album', 'albumartist', 'track', 'disc', 'date', 'picture')";
}

void Library::typed_for_another(int64_t file, bool of_its_album) {
	db_.prepare("INSERT OR IGNORE INTO track_edits (track, field, value) SELECT track, '?' || field, '' FROM track_edits WHERE track IN (SELECT id FROM tracks WHERE file = ?)"
	            " AND substr(field, 1, 1) <> '?' AND field <> 'picture'" + std::string(of_its_album ? std::string(" AND field IN ") + kOfItsAlbum : ""))
		.bind(1, file).run();
}

int64_t Library::take_over(int64_t gone, int64_t there, bool& read_again, bool on_another_album) {
	read_again = false;
	struct Pair {
		int64_t old, now;
		bool rate;                                    // the listener's rating of the old one goes over
	};
	std::vector<Pair> pairs;
	std::vector<int64_t> alone;                       // tracks of the gone file the copy does not hold
	{
		Statement both = db_.prepare(kBothFiles);
		both.bind(1, gone).bind(2, there);
		while (both.step()) {
			if (both.integer(1) == 0) alone.push_back(both.integer(0));
			else if (both.integer(3) != 0) return 0;
			else pairs.push_back({both.integer(0), both.integer(1), both.integer(2) != 0});
		}
	}
	bool unread = false;
	int64_t root = 0, time = 0;
	std::string path;
	{
		Statement file = db_.prepare("SELECT root, path, mtime, problem IS NOT NULL, EXISTS (SELECT 1 FROM tracks WHERE file = files.id) FROM files WHERE id = ?");
		file.bind(1, there);
		if (!file.step()) return 0;
		root = file.integer(0);
		path = file.text(1);
		time = file.integer(2);
		read_again = file.integer(3) != 0;
		unread = file.integer(4) == 0;
	}
	if (unread) {
		// Nothing of it is known (its reader took too long, say): the gone file is there now, and moves
		// with its tracks as they are.
		Together change(*this);
		bool as_it_was = false;
		{
			Statement old = db_.prepare("SELECT mtime = ? AND again = 0 FROM files WHERE id = ?");
			old.bind(1, time).bind(2, gone);
			as_it_was = old.step() && old.integer(0) != 0;
		}
		read_again = !as_it_was || called_otherwise_at(gone, path);
		db_.prepare("DELETE FROM files WHERE id = ?").bind(1, there).run();
		move_file(gone, root, path);
		if (read_again) db_.prepare("UPDATE files SET again = 1 WHERE id = ?").bind(1, gone).run();
		change.done();
		return gone;
	}
	Together change(*this);
	for (const Pair& p : pairs) {
		if (p.rate) db_.prepare("UPDATE tracks SET rating = (SELECT rating FROM tracks WHERE id = ?1) WHERE id = ?2").bind(1, p.old).bind(2, p.now).run();
		// The plays of both; what was taken in from another player for both of them counts once.
		db_.prepare("UPDATE tracks SET play_count = tracks.play_count + o.play_count - o.twice, skip_count = tracks.skip_count + o.skip_count - o.skipped_twice,"
		            " last_played = NULLIF(MAX(COALESCE(tracks.last_played, 0), COALESCE(o.last_played, 0)), 0), added = MIN(tracks.added, o.added)"
		            " FROM (SELECT play_count, skip_count, last_played, added,"
		            "  (SELECT CAST(TOTAL(MIN(a.plays, b.plays)) AS INTEGER) FROM imported a JOIN imported b ON b.source = a.source WHERE a.track = ?1 AND b.track = ?2) AS twice,"
		            "  (SELECT CAST(TOTAL(MIN(a.skips, b.skips)) AS INTEGER) FROM imported a JOIN imported b ON b.source = a.source WHERE a.track = ?1 AND b.track = ?2) AS skipped_twice"
		            "  FROM tracks WHERE id = ?1) o WHERE tracks.id = ?2").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("INSERT INTO imported (source, track, plays, skips) SELECT source, ?2, plays, skips FROM imported WHERE track = ?1"
		            " ON CONFLICT (source, track) DO UPDATE SET plays = MAX(plays, excluded.plays), skips = MAX(skips, excluded.skips)").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("UPDATE tracks SET measured_lufs = o.measured_lufs, measured_peak = o.measured_peak, measured_seconds = o.measured_seconds, measured_album_lufs = o.measured_album_lufs,"
		            " measured_album_peak = o.measured_album_peak, measured_album_tracks = o.measured_album_tracks, measured_by = o.measured_by"
		            " FROM (SELECT * FROM tracks WHERE id = ?1) o WHERE tracks.id = ?2 AND tracks.measured_lufs IS NULL AND o.measured_lufs IS NOT NULL").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("UPDATE listens SET track = ?2 WHERE track = ?1").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("INSERT INTO left_off (track, seconds, at) SELECT ?2, seconds, at FROM left_off WHERE track = ?1"
		            " ON CONFLICT (track) DO UPDATE SET seconds = excluded.seconds, at = excluded.at WHERE excluded.at > at").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("UPDATE playlist_items SET track = ?2, path = (SELECT (CASE WHEN r.path = '/' THEN '' ELSE r.path END) || '/' || f.path FROM files f JOIN roots r ON r.id = f.root WHERE f.id = ?3)"
		            " WHERE track = ?1").bind(1, p.old).bind(2, p.now).bind(3, there).run();
		db_.prepare("UPDATE OR IGNORE notes SET track = ?2 WHERE track = ?1").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("UPDATE OR IGNORE editions SET track = ?2 WHERE track = ?1").bind(1, p.old).bind(2, p.now).run();
		if (on_another_album) db_.prepare("DELETE FROM track_edits WHERE track = ? AND LTRIM(field, '?') IN " + std::string(kOfItsAlbum)).bind(1, p.old).run();
		db_.prepare("DELETE FROM track_edits WHERE track = ?1 AND substr(field, 1, 1) = '?' AND EXISTS (SELECT 1 FROM track_edits b WHERE b.track = ?2 AND b.field = substr(track_edits.field, 2))").bind(1, p.old).bind(2, p.now).run();
		db_.prepare("UPDATE OR IGNORE track_edits SET track = ?2 WHERE track = ?1").bind(1, p.old).bind(2, p.now).run();
		read_again = read_again || db_.changes() > 0;
		// An album that was moved has not just arrived.
		db_.prepare("UPDATE albums SET added = MIN(added, COALESCE((SELECT a.added FROM albums a JOIN tracks t ON t.album = a.id WHERE t.id = ?1), added))"
		            " WHERE id = (SELECT album FROM tracks WHERE id = ?2)").bind(1, p.old).bind(2, p.now).run();
	}
	for (const int64_t track : alone) {
		db_.prepare("UPDATE tracks SET file = ? WHERE id = ?").bind(1, there).bind(2, track).run();
		set_aside(track);
	}
	Statement albums = db_.prepare("SELECT DISTINCT album FROM tracks WHERE file IN (?, ?) AND album IS NOT NULL");
	albums.bind(1, gone).bind(2, there);
	while (albums.step()) touched_albums_.insert(albums.integer(0));
	albums.reset();
	db_.prepare("UPDATE files SET added = MIN(added, (SELECT added FROM files WHERE id = ?1)) WHERE id = ?2").bind(1, gone).bind(2, there).run();
	db_.prepare("DELETE FROM files WHERE id = ?").bind(1, gone).run();
	if (read_again) db_.prepare("UPDATE files SET again = 1 WHERE id = ?").bind(1, there).run();
	change.done();
	return there;
}

void Library::set_folder_images(int64_t root, const std::vector<FolderImage>& images) {
	Together change(*this);
	db_.prepare("DELETE FROM folder_images WHERE root = ?").bind(1, root).run();
	Statement add = db_.prepare("INSERT INTO folder_images (root, folder, name, size, mtime) VALUES (?, ?, ?, ?, ?)");
	for (const FolderImage& image : images) add.bind(1, root).bind(2, image.folder).bind(3, image.name).bind(4, image.size).bind(5, image.mtime).run();
	change.done();
}

namespace {

// How well an image's name says "I am the front cover": higher is better, 0 says nothing, and
// less than 0 says it is something else (the back, the disc, the inside). The names are those
// collectors and ripping programs use, including the sets of scans called "Cover Out", "Cover In",
// "Booklet Out", "Booklet 02-03", "Disc".
int cover_rank(const std::string& name) {
	const std::string stem = fold(stem_of(name));
	const std::vector<std::string> words = fold_words(stem);
	const auto has_word = [&](std::initializer_list<const char*> any) {
		for (const char* w : any)
			if (std::find(words.begin(), words.end(), w) != words.end()) return true;
		return false;
	};
	const auto has = [&](const char* part) { return stem.find(part) != std::string::npos; };
	if (stem == "cover" || stem == "front" || stem == "folder") return 6;
	if (stem == "album" || stem == "albumart" || stem == "albumartlarge" || stem == "front cover" || stem == "cover front" || stem == "frontcover") return 5;
	if (has_word({"back", "rear", "inlay", "tray", "inside", "in", "side", "spine", "disc", "disk", "cd", "dvd", "sacd", "label", "matrix", "obi"}) && !has("front")) return -1;
	if (has("front")) return 4;
	if (stem == "thumb" || stem == "thumbnail") return 3;          // small, but it is the front
	// Of a set of scans, the outside of the booklet is where the front cover is; the outside of the
	// case ("Cover Out") has it too in some kinds of case, and the back in others.
	if (has("booklet") && has_word({"out"})) return 3;
	if (has("cover")) return has_word({"out"}) ? 2 : 3;
	if (stem.rfind("albumart", 0) == 0) return 1;                  // the small copies some programs leave behind
	return 0;
}

}  // namespace

void Library::refresh_covers(const std::vector<int64_t>* only) {
	Together change(*this);
	struct Place {
		int64_t root;
		std::string root_path, folder;
	};
	std::vector<int64_t> ids;
	if (only) {
		ids = *only;
	} else {
		Statement albums = db_.prepare("SELECT id FROM albums");
		while (albums.step()) ids.push_back(albums.integer(0));
	}
	Statement folders = db_.prepare("SELECT DISTINCT f.root, r.path, f.folder FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root WHERE t.album = ? AND t.present = 1");
	Statement images = db_.prepare("SELECT name, size, mtime FROM folder_images WHERE root = ? AND folder = ?");
	Statement inside = db_.prepare("SELECT r.path, f.path, f.size, f.mtime FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root"
	                               " WHERE t.album = ? AND t.present = 1 AND f.has_picture = 1 ORDER BY t.disc, t.track, f.path LIMIT 1");
	Statement set = db_.prepare("UPDATE albums SET cover = ?, cover_embedded = ?, cover_mark = ? WHERE id = ? AND (cover IS NOT ?1 OR cover_embedded <> ?2 OR cover_mark <> ?3)");
	// What tells a picture from another under the same name: the size and time of its file.
	const auto mark_of = [](int64_t size, int64_t time) { return (int64_t)((uint64_t)size * 1000003u + (uint64_t)time + 1); };
	Statement chosen = db_.prepare("SELECT e.value FROM track_edits e JOIN tracks t ON t.id = e.track WHERE t.album = ? AND e.field = 'picture' AND e.value <> '' ORDER BY t.disc, t.track LIMIT 1");
	for (const int64_t album : ids) {
		// Where to look: the folders its files lie in, the album's own folder above the folders of
		// its discs, and the folders collectors keep scans in.
		std::vector<Place> places;
		folders.bind(1, album);
		while (folders.step()) {
			const Place file{folders.integer(0), folders.text(1), folders.text(2)};
			const std::string of_album = album_folder(file.folder);
			for (const std::string& folder : {of_album, file.folder})
				if (std::none_of(places.begin(), places.end(), [&](const Place& p) { return p.root == file.root && p.folder == folder; })) places.push_back({file.root, file.root_path, folder});
		}
		folders.reset();
		const size_t own = places.size();
		for (size_t i = 0; i < own; ++i)
			for (const char* sub : {"Covers", "covers", "Cover", "cover", "Artwork", "artwork", "Scans", "scans", "Art", "art"})
				places.push_back({places[i].root, places[i].root_path, places[i].folder.empty() ? sub : places[i].folder + "/" + sub});
		// The best image by name; of equals the larger file. After that, and after a picture inside
		// the files: an image that is alone in its folder whatever it is called, and last the first
		// by name of those that do not say they are something else (page one of a scanned booklet).
		std::string best, lone, first;
		int64_t best_mark = 0, lone_mark = 0, first_mark = 0;
		int best_rank = 0;
		int64_t best_size = -1;
		for (size_t i = 0; i < places.size(); ++i) {
			const Place& place = places[i];
			images.bind(1, place.root).bind(2, place.folder);
			int count = 0;
			std::string only;
			int64_t only_mark = 0;
			while (images.step()) {
				const std::string name = images.text(0);
				const int64_t size = images.integer(1);
				const int64_t mark = mark_of(size, images.integer(2));
				const std::string full = (place.root_path == "/" ? std::string() : place.root_path) + "/" + (place.folder.empty() ? name : place.folder + "/" + name);
				++count;
				only = full;
				only_mark = mark;
				const int said = cover_rank(name);
				const int rank = said * 2 + (i < own ? 1 : 0);       // the album's own folders before the side folders
				if (said > 0 && (rank > best_rank || (rank == best_rank && size > best_size))) {
					best = full;
					best_mark = mark;
					best_rank = rank;
					best_size = size;
				}
				if (said == 0 && (first.empty() || sort_key(full) < sort_key(first))) {
					first = full;
					first_mark = mark;
				}
			}
			images.reset();
			if (count == 1 && lone.empty() && i < own) {
				lone = only;
				lone_mark = only_mark;
			}
		}
		std::string cover = best;
		int64_t cover_mark = best_mark;
		bool embedded = false;
		// What the listener chose goes before all of it, while the file is there.
		chosen.bind(1, album);
		if (chosen.step()) {
			std::error_code ec;
			if (std::filesystem::exists(chosen.text(0), ec)) {
				cover = chosen.text(0);
				const auto size = std::filesystem::file_size(cover, ec);
				const auto time = std::filesystem::last_write_time(cover, ec);
				cover_mark = ec ? 0 : mark_of((int64_t)size, (int64_t)time.time_since_epoch().count());
			}
		}
		chosen.reset();
		if (cover.empty()) {
			inside.bind(1, album);
			if (inside.step()) {
				cover = (inside.text(0) == "/" ? std::string() : inside.text(0)) + "/" + inside.text(1);
				cover_mark = mark_of(inside.integer(2), inside.integer(3));
				embedded = true;
			}
			inside.reset();
		}
		if (cover.empty()) {
			cover = lone;
			cover_mark = lone_mark;
		}
		if (cover.empty()) {
			cover = first;
			cover_mark = first_mark;
		}
		if (cover.empty()) {
			set.bind_null(1);
			cover_mark = 0;
		} else {
			set.bind(1, cover);
		}
		set.bind(2, embedded ? 1 : 0).bind(3, cover_mark).bind(4, album).run();
	}
	change.done();
}

std::vector<Library::MissingFile> Library::missing_files() {
	std::vector<MissingFile> out;
	Statement all = db_.prepare("SELECT id, size, mtime, name, COALESCE(fingerprint, ''), root, folder, COALESCE(signature, ''), came, added, again FROM files WHERE missing_since IS NOT NULL");
	while (all.step())
		out.push_back({all.integer(0), all.integer(1), all.integer(2), all.text(3), all.integer(5), all.text(6), all.text(4), all.text(7), all.integer(8), all.integer(9), all.integer(10) != 0});
	return out;
}

void Library::forget_file(int64_t file) {
	Together change(*this);
	Statement albums = db_.prepare("SELECT DISTINCT album FROM tracks WHERE file = ? AND album IS NOT NULL");
	albums.bind(1, file);
	while (albums.step()) touched_albums_.insert(albums.integer(0));
	albums.reset();
	db_.prepare("DELETE FROM files WHERE id = ?").bind(1, file).run();
	change.done();
}

std::vector<int64_t> Library::finish_changes(int64_t forget_missing_after, const std::function<bool(const std::string&, const std::string&)>& away, const std::unordered_set<int64_t>& keep) {
	Together change(*this);
	if (forget_missing_after >= 0) {
		std::vector<int64_t> files;
		Statement gone = db_.prepare("SELECT f.id, r.path, f.folder, f.missing_since FROM files f JOIN roots r ON r.id = f.root WHERE f.missing_since IS NOT NULL");
		const auto away_for = days_away();
		while (gone.step())
			if (away_for(gone.integer(3)) >= forget_missing_after && !keep.count(gone.integer(0)) && (!away || !away(gone.text(1), gone.text(2)))) files.push_back(gone.integer(0));
		gone.reset();
		for (const int64_t file : files) forget_file(file);
	}
	// Also those a change of before touched, whose round was never finished (keep_touched).
	{
		Statement due = db_.prepare("SELECT album FROM albums_due");
		while (due.step()) touched_albums_.insert(due.integer(0));
	}
	// Tracks that say whose the album is and not which edition (no MusicBrainz id) belong to the
	// edition of that title and artist in the same folder that does say it, where there is exactly
	// one (a tagger's run that did not get to every file): two editions beside them stay apart.
	{
		const std::unordered_set<int64_t> touched = touched_albums_;
		std::unordered_set<std::string> places;
		for (const int64_t album : touched) {
			Statement where = db_.prepare("SELECT place FROM albums WHERE id = ?");
			where.bind(1, album);
			if (where.step()) places.insert(where.text(0));
		}
		for (const std::string& place : places) {
			// By the folded artist: the album without an id, and those with one.
			std::map<std::string, std::pair<int64_t, std::vector<int64_t>>> by_artist;
			Statement same = db_.prepare("SELECT id, key FROM albums WHERE place = ? AND EXISTS (SELECT 1 FROM tracks t WHERE t.album = albums.id)");
			same.bind(1, place);
			while (same.step()) {
				const std::string key = same.text(1);
				const size_t last = key.rfind('\x1f');
				if (last == std::string::npos || last <= place.size()) continue;
				const std::string artist = key.substr(place.size() + 1, last - place.size() - 1), mb = key.substr(last + 1);
				auto& group = by_artist[artist];
				if (mb.empty()) group.first = same.integer(0);
				else group.second.push_back(same.integer(0));
			}
			for (const auto& [artist, group] : by_artist) {
				if (artist.empty() || group.first == 0 || group.second.size() != 1) continue;
				db_.prepare("UPDATE tracks SET album = ? WHERE album = ?").bind(1, group.second[0]).bind(2, group.first).run();
				touched_albums_.insert(group.first);
				touched_albums_.insert(group.second[0]);
			}
		}
	}
	// Tracks that name an album but not whose it is belong to the album of that title in the same
	// folder, if there is exactly one that says whose it is (a file or two without that tag, or
	// without any tags, beside the tagged ones). Counted are albums that still have tracks: the
	// ones a change has just emptied go only below, and with them counted, a compilation whose
	// untagged files had each been an album of their own stayed apart from its tagged files.
	{
		const std::unordered_set<int64_t> touched = touched_albums_;
		for (const int64_t album : touched) {
			Statement where = db_.prepare("SELECT place FROM albums WHERE id = ?");
			where.bind(1, album);
			if (!where.step()) continue;
			const std::string place = where.text(0);
			where.reset();
			std::vector<int64_t> named, unnamed;
			Statement same = db_.prepare("SELECT id, names_artist FROM albums WHERE place = ? AND EXISTS (SELECT 1 FROM tracks t WHERE t.album = albums.id)");
			same.bind(1, place);
			while (same.step()) (same.integer(1) ? named : unnamed).push_back(same.integer(0));
			if (named.size() != 1 || unnamed.empty()) continue;
			for (const int64_t other : unnamed) {
				db_.prepare("UPDATE tracks SET album = ? WHERE album = ?").bind(1, named[0]).bind(2, other).run();
				touched_albums_.insert(other);
			}
			touched_albums_.insert(named[0]);
		}
	}
	const std::unordered_set<int64_t> albums = std::move(touched_albums_);
	touched_albums_.clear();
	for (const int64_t album : albums) refresh_album(album);
	touched_albums_.clear();
	db_.exec("DELETE FROM albums_due");
	db_.exec("DELETE FROM albums WHERE NOT EXISTS (SELECT 1 FROM tracks t WHERE t.album = albums.id)");
	db_.exec("DELETE FROM people WHERE NOT EXISTS (SELECT 1 FROM credits c WHERE c.person = people.id)");
	db_.exec("DELETE FROM genres WHERE NOT EXISTS (SELECT 1 FROM track_genres g WHERE g.genre = genres.id)");
	settle_spellings();
	relink_playlists();
	change.done();
	return std::vector<int64_t>(albums.begin(), albums.end());
}

// --- Questions -----------------------------------------------------------------------------------

std::vector<TrackRow> Library::track_rows(Statement& s, double enough_seconds) {
	std::vector<TrackRow> out;
	double total = 0;
	while ((enough_seconds <= 0 || total <= enough_seconds) && s.step()) {
		TrackRow t;
		t.id = s.integer(0);
		t.album_id = s.integer(1);
		const std::string root = s.text(2);
		t.path = (root == "/" ? std::string() : root) + "/" + s.text(3);
		t.subtrack = (int)s.integer(4);
		t.area = (int)s.integer(5);
		t.alternate = s.integer(6) != 0;
		t.title = s.text(7);
		t.artist = s.text(8);
		t.album = s.text(9);
		t.album_artist = s.text(10);
		t.disc = (int)s.integer(11);
		t.track = (int)s.integer(12);
		t.disc_subtitle = s.text(13);
		t.work = s.text(14);
		t.movement = s.text(15);
		t.movement_number = (int)s.integer(16);
		t.date = s.text(17);
		t.seconds = s.real(18);
		t.format = s.text(19);
		t.rate = (int)s.integer(20);
		t.channels = (int)s.integer(21);
		t.bits = (int)s.integer(22);
		t.kbps = (int)s.integer(23);
		t.lossless = s.integer(24) != 0;
		t.rating = (int)s.integer(25);
		t.play_count = (int)s.integer(26);
		t.skip_count = (int)s.integer(27);
		t.last_played = s.integer(28);
		t.added = s.integer(29);
		t.guessed = (int)(s.integer(30) & GuessedNames);
		t.from = s.real(31);
		t.to = s.real(32);
		t.present = s.integer(33) != 0;
		t.note = s.text(43);
		// How loud it is: Arietta's own measurement where there is one that still fits the track
		// (its length is what was measured), else what the file's tags say.
		LoudnessValues& l = t.loudness;
		// (What was stored fits by its length: a track that could not be measured has no loudness
		// of its own there, and its album's from the tracks that could.)
		const bool fits = !s.is_null(40) && std::fabs(s.real(40) - t.seconds) < 0.01;
		if (fits && !s.is_null(38) && s.real(38) > -100.0) {
			l.has_track = true;
			l.track_gain_db = kReferenceLufs - s.real(38);
			l.track_peak = s.real(39);
			t.measured = true;
		} else if (!s.is_null(34)) {
			l.has_track = true;
			l.track_gain_db = s.real(34);
			l.track_peak = s.real(35);
		}
		if (fits && !s.is_null(41) && s.real(41) > -100.0) {
			l.has_album = true;
			l.album_gain_db = kReferenceLufs - s.real(41);
			l.album_peak = s.real(42);
		} else if (!s.is_null(36)) {
			l.has_album = true;
			l.album_gain_db = s.real(36);
			l.album_peak = s.real(37);
		}
		if (t.album_id != 0) l.album = "album " + std::to_string(t.album_id) + (t.alternate ? " other form" : "");
		total += t.seconds;
		out.push_back(std::move(t));
	}
	return out;
}

std::vector<AlbumRow> Library::albums(const AlbumQuery& q) {
	using Order = AlbumQuery::Order;
	std::string sql = kAlbumSelect;
	// What is added up over an album's tracks, for the orders that need it.
	if (q.order == Order::Played || q.order == Order::Plays || q.order == Order::Rating)
		sql += "LEFT JOIN (SELECT album, MAX(COALESCE(last_played, 0)) AS played, SUM(play_count) AS plays, AVG(NULLIF(rating, 0)) AS rating"
		       " FROM tracks WHERE present = 1 AND album IS NOT NULL GROUP BY album) s ON s.album = a.id ";
	sql += "WHERE a.tracks > 0";
	// The values in the order of their places.
	std::vector<std::variant<int64_t, double, std::string>> values;
	if (q.person) {
		sql += " AND a.id IN (SELECT t.album FROM credits c JOIN tracks t ON t.id = c.track WHERE c.person = ? AND c.role = ? AND t.present = 1)";
		values.emplace_back(q.person);
		values.emplace_back((int64_t)q.role);
	}
	if (q.genre) {
		sql += " AND a.id IN (SELECT t.album FROM track_genres g JOIN tracks t ON t.id = g.track WHERE g.genre = ? AND t.present = 1)";
		values.emplace_back(q.genre);
	}
	if (q.pictured) sql += " AND a.cover <> ''";      // (none: NULL, which is not <> anything)
	if (q.year_from) {
		sql += " AND a.year >= ?";
		values.emplace_back((int64_t)q.year_from);
	}
	if (q.year_to) {
		sql += " AND a.year <= ? AND a.year > 0";
		values.emplace_back((int64_t)q.year_to);
	}
	if (q.having && !q.having->where.empty()) {
		// (The album of the rule's own tables is the inner "a".)
		sql += std::string(" AND a.id IN (SELECT t.album FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root LEFT JOIN albums a ON a.id = t.album"
		                   " WHERE t.present = 1 AND t.album IS NOT NULL") + (q.having->any_form ? "" : " AND t.alternate = 0") + " AND (" + q.having->where + "))";
		const size_t places = (size_t)std::count(q.having->where.begin(), q.having->where.end(), '?');
		for (size_t i = 0; i < places && i < q.having->values.size(); ++i) values.push_back(q.having->values[i]);
	}
	const std::string way = q.descending ? " DESC" : "";
	switch (q.order) {
	case Order::Artist: sql += " ORDER BY a.artist_sort" + way + ", a.year, a.sort"; break;
	case Order::Title: sql += " ORDER BY a.sort" + way + ", a.artist_sort"; break;
	case Order::Year: sql += " ORDER BY a.year" + way + ", a.artist_sort, a.sort"; break;
	case Order::Added: sql += " ORDER BY a.added" + way + ", a.id" + way; break;
	case Order::Played: sql += " ORDER BY COALESCE(s.played, 0)" + way + ", a.artist_sort, a.sort"; break;
	case Order::Plays: sql += " ORDER BY COALESCE(s.plays, 0)" + way + ", a.artist_sort, a.sort"; break;
	case Order::Tracks: sql += " ORDER BY a.tracks" + way + ", a.artist_sort, a.sort, a.id"; break;
	case Order::Format: sql += " ORDER BY a.format COLLATE NOCASE" + way + ", a.channels" + way + ", a.artist_sort, a.sort, a.id"; break;
	case Order::Length: sql += " ORDER BY a.seconds" + way + ", a.artist_sort, a.sort"; break;
	case Order::Rating: sql += " ORDER BY COALESCE(s.rating, 0)" + way + ", a.artist_sort, a.sort"; break;
	case Order::Random:
		sql += " ORDER BY at_random(a.id, ?), a.id";
		values.emplace_back((int64_t)q.seed);
		break;
	}
	// (With the editions together, what is left out is known only afterwards: the limit then too.)
	if (q.limit > 0 && !q.editions_together) {
		sql += " LIMIT ? OFFSET ?";
		values.emplace_back((int64_t)q.limit);
		values.emplace_back((int64_t)q.offset);
	}
	Statement s = db_.prepare(sql.c_str());
	for (size_t i = 0; i < values.size(); ++i) {
		const int place = (int)i + 1;
		if (const int64_t* whole = std::get_if<int64_t>(&values[i])) s.bind(place, *whole);
		else if (const double* real = std::get_if<double>(&values[i])) s.bind(place, *real);
		else s.bind(place, std::string_view(std::get<std::string>(values[i])));
	}
	std::vector<AlbumRow> out;
	while (s.step()) out.push_back(album_row(s));
	const auto families = editions();
	for (AlbumRow& a : out)
		if (const auto it = families.find(a.id); it != families.end()) {
			a.editions = it->second.albums;
			a.preferred_edition = it->second.preferred;
		}
	if (q.editions_together && !families.empty()) {
		// One a family, at the place of the first found: the preferred one where it was found too.
		std::unordered_map<int64_t, size_t> shown;   // family: where its album stands in `together`
		std::vector<AlbumRow> together;
		for (AlbumRow& a : out) {
			const auto it = families.find(a.id);
			if (it == families.end()) {
				together.push_back(std::move(a));
				continue;
			}
			const auto [at, first] = shown.emplace(it->second.family, together.size());
			if (first) together.push_back(std::move(a));
			else if (a.preferred_edition && !together[at->second].preferred_edition) together[at->second] = std::move(a);
		}
		out = std::move(together);
	}
	if (q.limit > 0 && q.editions_together) {
		out.erase(out.begin(), out.begin() + (long)std::min(out.size(), (size_t)std::max(q.offset, 0)));
		if (out.size() > (size_t)q.limit) out.resize((size_t)q.limit);
	}
	return out;
}

std::vector<std::pair<std::string, int>> Library::formats() {
	Statement s = db_.prepare("SELECT format, COUNT(*) FROM tracks WHERE present = 1 AND alternate = 0 AND COALESCE(format, '') <> '' GROUP BY format ORDER BY COUNT(*) DESC, format");
	std::vector<std::pair<std::string, int>> out;
	while (s.step()) out.emplace_back(s.text(0), (int)s.integer(1));
	return out;
}

std::vector<int> Library::decades() {
	Statement s = db_.prepare("SELECT DISTINCT (year / 10) * 10 FROM albums WHERE tracks > 0 AND year > 0 ORDER BY 1");
	std::vector<int> out;
	while (s.step()) out.push_back((int)s.integer(0));
	return out;
}

bool Library::album(int64_t id, AlbumRow& out) {
	Statement s = db_.prepare((std::string(kAlbumSelect) + "WHERE a.id = ?").c_str());
	s.bind(1, id);
	if (!s.step()) return false;
	out = album_row(s);
	const auto families = editions();
	if (const auto it = families.find(id); it != families.end()) {
		out.editions = it->second.albums;
		out.preferred_edition = it->second.preferred;
	}
	return true;
}

std::vector<TrackRow> Library::album_tracks(int64_t album, bool alternates) {
	const std::string sql = std::string(kTrackSelect) + "WHERE t.album = ? AND t.present = 1" + (alternates ? "" : " AND t.alternate = 0") +
	                        " ORDER BY t.alternate, t.area, t.disc, t.track, f.path, t.subtrack";
	Statement s = db_.prepare(sql.c_str());
	s.bind(1, album);
	return track_rows(s);
}

std::vector<TrackRow> Library::tracks_of_albums(const std::vector<int64_t>& albums) {
	// (The numbers are written into the statement: they are numbers, and there may be more of
	// them than a statement takes as values.)
	std::string sql = std::string(kTrackSelect) + "WHERE t.present = 1 AND t.alternate = 0 AND t.album IS NOT NULL";
	if (!albums.empty()) {
		sql += " AND t.album IN (";
		for (size_t i = 0; i < albums.size(); ++i) sql += (i ? "," : "") + std::to_string(albums[i]);
		sql += ")";
	}
	sql += " ORDER BY t.album, t.area, t.disc, t.track, f.path, t.subtrack";
	Statement s = db_.prepare(sql.c_str());
	return track_rows(s);
}

std::vector<TrackRow> Library::tracks(const std::vector<int64_t>& ids) {
	std::vector<TrackRow> out;
	out.reserve(ids.size());
	const size_t at_once = 4000;                       // a statement has a longest length
	for (size_t from = 0; from < ids.size(); from += at_once) {
		std::string sql = std::string(kTrackSelect) + "WHERE t.id IN (";
		for (size_t i = from; i < std::min(ids.size(), from + at_once); ++i) sql += (i > from ? "," : "") + std::to_string(ids[i]);
		sql += ")";
		Statement s = db_.prepare(sql.c_str());
		for (TrackRow& row : track_rows(s)) out.push_back(std::move(row));
	}
	return out;
}

bool Library::track(int64_t id, TrackRow& out) {
	Statement s = db_.prepare((std::string(kTrackSelect) + "WHERE t.id = ?").c_str());
	s.bind(1, id);
	std::vector<TrackRow> rows = track_rows(s);
	if (rows.empty()) return false;
	out = std::move(rows[0]);
	return true;
}

int64_t Library::next_number(const char* kind) {
	// (SQLite itself gives the highest number out again once its row is gone.)
	Statement s = db_.prepare("SELECT 1 + MAX(given, CASE kind WHEN 'track' THEN COALESCE((SELECT MAX(id) FROM tracks), 0) WHEN 'album' THEN COALESCE((SELECT MAX(id) FROM albums), 0)"
	                          " ELSE COALESCE((SELECT MAX(id) FROM playlists), 0) END) FROM numbers WHERE kind = ?");
	s.bind(1, kind).step();
	return s.integer(0);
}

int64_t Library::find_track(const TrackRef& ref) {
	// In each folder of the library that the file's path begins with, the file is looked up by
	// the rest of the path (there is an index for that; the folders are few).
	Statement s = db_.prepare("SELECT t.id FROM files f JOIN tracks t ON t.file = f.id WHERE f.root = ?1 AND f.path = ?2 AND t.subtrack = ?3 AND t.area = ?4 LIMIT 1");
	for (const Root& root : roots()) {
		const std::string base = root.path == "/" ? std::string() : root.path;
		if (ref.path.size() <= base.size() + 1 || ref.path.compare(0, base.size(), base) != 0 || ref.path[base.size()] != '/') continue;
		s.bind(1, root.id).bind(2, std::string_view(ref.path).substr(base.size() + 1)).bind(3, ref.subtrack).bind(4, ref.area == TrackRef::Area::Multichannel ? 1 : 0);
		const int64_t found = s.step() ? s.integer(0) : 0;
		s.reset();
		if (found) return found;
	}
	return 0;
}

// The statement for a rule: `select` up to and including the tables t, f and r; `ordered`: in
// the rule's order and with its limit of tracks (without, in no order and all of them).
Statement Library::rule_statement(const TrackQuery& query, const std::string& select, bool ordered) {
	std::string sql = select + "LEFT JOIN albums a ON a.id = t.album WHERE t.present = 1";
	if (!query.any_form) sql += " AND t.alternate = 0";
	if (!query.where.empty()) sql += " AND (" + query.where + ")";
	// The values come in the order of their places: those of the conditions, then those of the order.
	size_t values = query.values.size();
	if (ordered) {
		sql += " ORDER BY " + (query.order.empty() ? std::string("a.artist_sort, a.year, a.sort, t.album, t.disc, t.track, f.path, t.subtrack") : query.order);
		if (query.limit_tracks > 0) sql += " LIMIT " + std::to_string(query.limit_tracks);
	} else {
		values = (size_t)std::count(query.where.begin(), query.where.end(), '?');
	}
	Statement s = db_.prepare(sql.c_str());
	for (size_t i = 0; i < values && i < query.values.size(); ++i) {
		const auto& value = query.values[i];
		const int place = (int)i + 1;
		if (const int64_t* whole = std::get_if<int64_t>(&value)) s.bind(place, *whole);
		else if (const double* real = std::get_if<double>(&value)) s.bind(place, *real);
		else s.bind(place, std::string_view(std::get<std::string>(value)));
	}
	return s;
}

// A duration usually needs only a short prefix. With LIMIT SQLite can
// retain just those rows instead of sorting the entire library. If every
// row fits, retry without the provisional cap, even for zero-length tracks.
template <class Read>
static void read_rule(const TrackQuery& query, Read read) {
	if (query.limit_seconds > 0 && !query.limit_tracks) {
		TrackQuery first = query;
		first.limit_tracks = 128;
		if (read(first) < first.limit_tracks) return;
	}
	read(query);
}

void Library::totals_where(const TrackQuery& query, int& entries, double& seconds) {
	read_rule(query, [&](const TrackQuery& page) {
		entries = 0;
		seconds = 0;
		// Where nothing is cut off, the order is of no matter and only the lengths are read.
		const bool cut = page.limit_tracks > 0 || page.limit_seconds > 0;
		// Both foreign keys are mandatory. LEFT JOIN lets SQLite omit either
		// lookup when the rule and its order do not need the path.
		Statement s = rule_statement(page, "SELECT t.seconds FROM tracks t LEFT JOIN files f ON f.id = t.file LEFT JOIN roots r ON r.id = f.root ", cut);
		while (s.step()) {
			const double length = s.real(0);
			if (page.limit_seconds > 0 && seconds + length > page.limit_seconds) break;
			seconds += length;
			++entries;
		}
		return entries;
	});
}

std::vector<TrackRow> Library::tracks_where(const TrackQuery& query) {
	std::vector<TrackRow> rows;
	read_rule(query, [&](const TrackQuery& page) {
		Statement s = rule_statement(page, kTrackSelect, true);
		rows = track_rows(s, page.limit_seconds);
		if (page.limit_seconds > 0) {
			double total = 0;
			size_t keep = 0;
			while (keep < rows.size() && total + rows[keep].seconds <= page.limit_seconds) total += rows[keep++].seconds;
			rows.resize(keep);
		}
		return (int)rows.size();
	});
	return rows;
}

bool Library::parse_rule(std::string_view rule, TrackQuery& out, QueryError* error, int64_t playlist) {
	RuleContext context;
	context.playlist = [this](const std::string& name, int64_t& id, std::string& found) {
		id = find_playlist(name);
		Statement s = db_.prepare("SELECT rule FROM playlists WHERE id = ?");
		s.bind(1, id);
		if (id == 0 || !s.step()) return 0;
		if (s.is_null(0)) return 1;
		found = s.text(0);
		return 2;
	};
	context.self = playlist;
	return parse_query(rule, now(), out, error, &context);
}

bool Library::find_by_rule(const std::string& rule, std::vector<TrackRow>& out, QueryError* error, int64_t playlist) {
	TrackQuery query;
	if (!parse_rule(rule, query, error, playlist)) return false;
	out = tracks_where(query);
	return true;
}

std::vector<TrackRow> Library::file_tracks(const std::string& given) {
	const std::string path = kept_path(given);
	Statement s = db_.prepare((std::string(kTrackSelect) + "WHERE f.root = ?1 AND f.path = ?2 AND t.present = 1 ORDER BY t.area, t.subtrack").c_str());
	for (const Root& root : roots()) {
		const std::string base = root.path == "/" ? std::string() : root.path;
		if (path.size() <= base.size() + 1 || path.compare(0, base.size(), base) != 0 || path[base.size()] != '/') continue;
		s.bind(1, root.id).bind(2, std::string_view(path).substr(base.size() + 1));
		std::vector<TrackRow> rows = track_rows(s);
		s.reset();
		if (!rows.empty()) return rows;
	}
	return {};
}

bool Library::holds_file(const std::string& given) {
	const std::string path = kept_path(given);
	Statement s = db_.prepare("SELECT 1 FROM files WHERE root = ?1 AND path = ?2");
	for (const Root& root : roots()) {
		const std::string base = root.path == "/" ? std::string() : root.path;
		if (path.size() <= base.size() + 1 || path.compare(0, base.size(), base) != 0 || path[base.size()] != '/') continue;
		s.bind(1, root.id).bind(2, std::string_view(path).substr(base.size() + 1));
		const bool held = s.step();
		s.reset();
		if (held) return true;
	}
	return false;
}

void Library::each_track(const std::function<void(const TrackRef&, const std::string& signature)>& said) {
	Statement s = db_.prepare("SELECT (CASE WHEN r.path = '/' THEN '' ELSE r.path END) || '/' || f.path, t.subtrack, t.area, t.part_from, t.part_to, f.signature"
	                          " FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root WHERE t.present = 1");
	TrackRef ref;
	while (s.step()) {
		ref.path = s.text(0);
		ref.subtrack = (int)s.integer(1);
		ref.area = s.integer(2) == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		ref.from = s.real(3);
		ref.to = s.real(4);
		said(ref, s.text(5));
	}
}

std::vector<PersonRow> Library::people(Role role) {
	Statement s = db_.prepare("SELECT p.id, p.name, COUNT(DISTINCT t.album), COUNT(DISTINCT t.id) FROM people p JOIN credits c ON c.person = p.id"
	                          " JOIN tracks t ON t.id = c.track WHERE c.role = ? AND t.present = 1 AND t.alternate = 0 GROUP BY p.id ORDER BY p.sort, p.name");
	s.bind(1, (int)role);
	std::vector<PersonRow> out;
	while (s.step()) out.push_back({s.integer(0), s.text(1), (int)s.integer(2), (int)s.integer(3)});
	return out;
}

bool classical_genre_key(const std::string& key) {
	// Folded names (text.h): the word for it in the languages of the music's makers, and the kinds
	// of it a genre names. Not "classic" alone: "Classic Rock". Not "rock opera".
	static const char* const kWords[] = {"classical", "klassik", "klassisch", "classique", "clasica", "clasico", "classica", "classico",
	                                     "klasicn", "klasick", "klasyczn", "klassisk", "klassiek", "klasszikus", "klasik", "классическ",
	                                     "opera", "baroque", "barock", "barocco", "chamber music", "kammermusik", "early music",
	                                     "choral", "orchestral", "symphonic music", "oratorio", "lieder", "art song"};
	if (key.find("rock") != std::string::npos || key.find("metal") != std::string::npos) return false;
	for (const char* w : kWords)
		if (key.find(w) != std::string::npos) return true;
	return false;
}

std::vector<PersonRow> Library::classical_composers() {
	std::vector<int64_t> genres;
	{
		Statement s = db_.prepare("SELECT id, key FROM genres");
		while (s.step())
			if (classical_genre_key(s.text(1))) genres.push_back(s.integer(0));
	}
	std::string in;
	for (int64_t g : genres) in += (in.empty() ? "" : ",") + std::to_string(g);
	const std::string classical = "COALESCE(t.work, '') <> ''" + (in.empty() ? std::string() : " OR t.id IN (SELECT track FROM track_genres WHERE genre IN (" + in + "))");
	const std::string sql = "SELECT p.id, p.name, COUNT(DISTINCT t.album), COUNT(DISTINCT t.id) FROM people p JOIN credits c ON c.person = p.id"
	                        " JOIN tracks t ON t.id = c.track WHERE c.role = ? AND t.present = 1 AND t.alternate = 0 GROUP BY p.id"
	                        " HAVING MAX(" + classical + ") ORDER BY p.sort, p.name";
	Statement s = db_.prepare(sql.c_str());
	s.bind(1, (int)Role::Composer);
	std::vector<PersonRow> out;
	while (s.step()) out.push_back({s.integer(0), s.text(1), (int)s.integer(2), (int)s.integer(3)});
	return out;
}

std::vector<GenreRow> Library::genres() {
	Statement s = db_.prepare("SELECT g.id, g.name, COUNT(DISTINCT t.album), COUNT(DISTINCT t.id) FROM genres g JOIN track_genres x ON x.genre = g.id"
	                          " JOIN tracks t ON t.id = x.track WHERE t.present = 1 AND t.alternate = 0 GROUP BY g.id ORDER BY g.key");
	std::vector<GenreRow> out;
	while (s.step()) out.push_back({s.integer(0), s.text(1), (int)s.integer(2), (int)s.integer(3)});
	return out;
}

std::vector<TrackRow> Library::person_tracks(int64_t person, Role role) {
	const std::string sql = std::string(kTrackSelect) + "LEFT JOIN albums a ON a.id = t.album WHERE t.present = 1 AND t.alternate = 0"
	                        " AND t.id IN (SELECT track FROM credits WHERE person = ? AND role = ?) ORDER BY a.year, a.sort, t.album, t.disc, t.track, f.path, t.subtrack";
	Statement s = db_.prepare(sql.c_str());
	s.bind(1, person).bind(2, (int)role);
	return track_rows(s);
}

std::string Library::person_name(int64_t person) {
	Statement s = db_.prepare("SELECT name FROM people WHERE id = ?");
	s.bind(1, person);
	return s.step() ? s.text(0) : std::string();
}

bool Library::credited(int64_t person, Role role) {
	Statement s = db_.prepare("SELECT 1 FROM credits c CROSS JOIN tracks t ON t.id = c.track WHERE c.person = ? AND c.role = ? AND t.present = 1 AND t.alternate = 0 LIMIT 1");
	s.bind(1, person).bind(2, (int)role);
	return s.step();
}

namespace {

// Texts compared with runs of figures as numbers: "symphony no 9" before "symphony no 10".
bool in_natural_order(const std::string& a, const std::string& b) {
	const auto digit = [](char c) { return c >= '0' && c <= '9'; };
	size_t i = 0, j = 0;
	while (i < a.size() && j < b.size()) {
		if (digit(a[i]) && digit(b[j])) {
			size_t ie = i, je = j;
			while (ie < a.size() && digit(a[ie])) ++ie;
			while (je < b.size() && digit(b[je])) ++je;
			size_t is = i, js = j;
			while (is + 1 < ie && a[is] == '0') ++is;
			while (js + 1 < je && b[js] == '0') ++js;
			if (ie - is != je - js) return ie - is < je - js;
			if (const int c = a.compare(is, ie - is, b, js, je - js); c != 0) return c < 0;
			i = ie;
			j = je;
		} else {
			if (a[i] != b[j]) return (unsigned char)a[i] < (unsigned char)b[j];
			++i;
			++j;
		}
	}
	return a.size() - i < b.size() - j;
}

int year_of(const std::string& date) {
	if (date.size() < 4) return 0;
	int year = 0;
	for (size_t i = 0; i < 4; ++i) {
		if (date[i] < '0' || date[i] > '9') return 0;
		year = year * 10 + (date[i] - '0');
	}
	return year;
}

}  // namespace

std::vector<WorkRow> Library::works_of(int64_t composer) {
	std::string composer_name;
	{
		Statement s = db_.prepare("SELECT name FROM people WHERE id = ?");
		s.bind(1, composer);
		if (s.step()) composer_name = s.text(0);
	}
	struct Work {
		WorkRow row;
		std::string key;
		std::vector<std::vector<TrackRow>> by_album;
		std::vector<std::pair<std::string, int>> spellings;     // how its tracks write its name, how often
	};
	std::vector<Work> works;
	std::unordered_map<std::string, size_t> work_at;
	Work loose;                                   // what names no work
	const auto add = [](Work& w, TrackRow&& t) {
		for (std::vector<TrackRow>& album : w.by_album)
			if (album.front().album_id == t.album_id) {
				album.push_back(std::move(t));
				return;
			}
		w.by_album.push_back({std::move(t)});
	};
	for (TrackRow& t : person_tracks(composer, Role::Composer)) {
		const std::string key = fold(t.work);
		if (key.empty()) {
			add(loose, std::move(t));
			continue;
		}
		const auto [at, fresh] = work_at.try_emplace(key, works.size());
		if (fresh) {
			works.push_back(Work{});
			works.back().key = key;
		}
		const auto it = works.begin() + (ptrdiff_t)at->second;
		auto spelling = std::find_if(it->spellings.begin(), it->spellings.end(), [&](const auto& sp) { return sp.first == t.work; });
		if (spelling == it->spellings.end()) it->spellings.emplace_back(t.work, 1);
		else ++spelling->second;
		add(*it, std::move(t));
	}
	// Its name as most of its tracks write it; of two as common, the one not all in capitals.
	const auto shouting = [](const std::string& text) {
		bool lower = false, upper = false;
		for (unsigned char c : text) {
			lower = lower || (c >= 'a' && c <= 'z');
			upper = upper || (c >= 'A' && c <= 'Z');
		}
		return upper && !lower;
	};
	for (Work& w : works) {
		const auto* best = &w.spellings.front();
		for (const auto& sp : w.spellings)
			if (sp.second > best->second || (sp.second == best->second && shouting(best->first) && !shouting(sp.first))) best = &sp;
		w.row.title = best->first;
	}
	std::stable_sort(works.begin(), works.end(), [](const Work& a, const Work& b) { return in_natural_order(a.key, b.key); });
	const std::string composer_key = fold(composer_name);
	const auto finish = [&](Work& w, bool movements) {
		for (std::vector<TrackRow>& album : w.by_album) {
			if (movements && std::all_of(album.begin(), album.end(), [](const TrackRow& t) { return t.movement_number > 0; }))
				std::stable_sort(album.begin(), album.end(), [](const TrackRow& a, const TrackRow& b) { return a.movement_number < b.movement_number; });
			WorkRecording r;
			r.album = album.front().album_id;
			r.album_title = album.front().album;
			for (const TrackRow& t : album) {
				r.tracks.push_back(t.id);
				r.seconds += t.seconds;
				if (!r.year) r.year = year_of(t.date);
				if (r.performers.empty() && !t.artist.empty() && fold(t.artist) != composer_key) r.performers = t.artist;
			}
			if (r.performers.empty() && fold(album.front().album_artist) != composer_key) r.performers = album.front().album_artist;
			w.row.recordings.push_back(std::move(r));
		}
		std::stable_sort(w.row.recordings.begin(), w.row.recordings.end(), [](const WorkRecording& a, const WorkRecording& b) {
			if ((a.year == 0) != (b.year == 0)) return b.year == 0;         // those without a year last
			if (a.year != b.year) return a.year < b.year;
			return fold(a.album_title) < fold(b.album_title);
		});
	};
	std::vector<WorkRow> out;
	for (Work& w : works) {
		finish(w, true);
		out.push_back(std::move(w.row));
	}
	if (!loose.by_album.empty()) {
		finish(loose, false);
		out.push_back(std::move(loose.row));
	}
	return out;
}

SearchResult Library::search(const std::string& text, int limit) {
	SearchResult out;
	const std::vector<std::string> words = fold_words(text);
	if (limit <= 0) limit = 50;
	if (words.empty()) {
		// Signs only ("!!!"): looked for as they are written, in the names themselves.
		const std::string signs = trim_spaces(text);
		if (signs.empty()) return out;
		const std::string like = "%" + like_literal(signs) + "%";
		const auto found = [&](const std::string& sql) {
			Statement s = db_.prepare(sql.c_str());
			s.bind(1, like).bind(2, limit);
			return s;
		};
		Statement tracks = found(std::string(kTrackSelect) + "WHERE t.present = 1 AND t.alternate = 0 AND (t.title LIKE ?1 ESCAPE '\\' OR t.artist LIKE ?1 ESCAPE '\\') ORDER BY t.sort, t.id LIMIT ?2");
		out.tracks = track_rows(tracks);
		Statement albums = found(std::string(kAlbumSelect) + "WHERE a.tracks > 0 AND (a.title LIKE ?1 ESCAPE '\\' OR a.artist LIKE ?1 ESCAPE '\\') ORDER BY a.artist_sort, a.year, a.sort LIMIT ?2");
		while (albums.step()) out.albums.push_back(album_row(albums));
		Statement people = found("SELECT p.id, p.name, COUNT(DISTINCT t.album), COUNT(DISTINCT t.id) FROM people p JOIN credits c ON c.person = p.id JOIN tracks t ON t.id = c.track"
		                         " WHERE t.present = 1 AND t.alternate = 0 AND p.name LIKE ?1 ESCAPE '\\' GROUP BY p.id ORDER BY COUNT(DISTINCT t.id) DESC, p.sort LIMIT ?2");
		while (people.step()) out.people.push_back({people.integer(0), people.text(1), (int)people.integer(2), (int)people.integer(3)});
		return out;
	}

	// Tracks: every word must begin a word of the track's texts; titles weigh most. Letters of a
	// script written without spaces are words of their own in the index (search_words): those of
	// a word asked for must then stand side by side in that order, which a phrase asks.
	std::string match;
	for (const std::string& w : words) match += (match.empty() ? "\"" : " \"") + search_words(w) + "\"*";
	{
		// Rank the eligible tracks first. Only the winners need file and
		// root lookups or the rest of the track columns.
		const std::string sql = std::string(kTrackSelect) +
		    "JOIN (SELECT t.id, bm25(track_search, 10.0, 6.0, 4.0, 2.0, 1.0, 1.0) AS score"
		    " FROM track_search JOIN tracks t ON t.id = track_search.rowid"
		    " WHERE track_search MATCH ? AND t.present = 1 AND t.alternate = 0"
		    " ORDER BY score, t.sort, t.id LIMIT ?) hits ON hits.id = t.id ORDER BY hits.score, t.sort, t.id";
		Statement s = db_.prepare(sql.c_str());
		s.bind(1, match).bind(2, limit);
		out.tracks = track_rows(s);
	}
	// Albums and people: the same rule on their names; a word with letters of a script written
	// without spaces anywhere in them.
	const auto pattern = [](const std::string& w) { return (has_unspaced_letters(w) ? "%" : "% ") + like_literal(w) + "%"; };
	std::string likes;
	for (size_t i = 0; i < words.size(); ++i) likes += " AND (' ' || %s) LIKE ?" + std::to_string(i + 1) + " ESCAPE '\\'";
	const auto with_column = [&](const char* column) {
		std::string sql = likes;
		for (size_t at = sql.find("%s"); at != std::string::npos; at = sql.find("%s")) sql.replace(at, 2, column);
		return sql;
	};
	{
		const std::string sql = std::string(kAlbumSelect) + "WHERE a.tracks > 0" + with_column("a.search") + " ORDER BY a.artist_sort, a.year, a.sort LIMIT ?" + std::to_string(words.size() + 1);
		Statement s = db_.prepare(sql.c_str());
		for (size_t i = 0; i < words.size(); ++i) s.bind((int)i + 1, pattern(words[i]));
		s.bind((int)words.size() + 1, limit);
		while (s.step()) out.albums.push_back(album_row(s));
	}
	{
		// Filter names before expanding their credits. Starting from credits
		// makes even a name with no matches read the whole track table.
		const std::string sql = "SELECT p.id, p.name, COUNT(DISTINCT t.album), COUNT(DISTINCT t.id) FROM people p"
		                        " CROSS JOIN credits c ON c.person = p.id CROSS JOIN tracks t ON t.id = c.track"
		                        " WHERE t.present = 1 AND t.alternate = 0" + with_column("p.key") + " GROUP BY p.id ORDER BY COUNT(DISTINCT t.id) DESC, p.sort LIMIT ?" +
		                        std::to_string(words.size() + 1);
		Statement s = db_.prepare(sql.c_str());
		for (size_t i = 0; i < words.size(); ++i) s.bind((int)i + 1, pattern(words[i]));
		s.bind((int)words.size() + 1, limit);
		while (s.step()) out.people.push_back({s.integer(0), s.text(1), (int)s.integer(2), (int)s.integer(3)});
	}
	return out;
}

// --- Loudness --------------------------------------------------------------------------------------

std::vector<Library::LoudnessJob> Library::loudness_work(bool again) {
	// Every track that is there, by album and form; tracks without an album each by itself.
	struct Seen {
		int64_t id, album;
		bool alternate, measured;
		int measured_with;
	};
	std::vector<Seen> all;
	// (A measurement of an older meter counts as none: the album is measured again.)
	Statement s = db_.prepare("SELECT t.id, COALESCE(t.album, 0), t.alternate, t.measured_lufs IS NOT NULL AND ABS(COALESCE(t.measured_seconds, -1) - t.seconds) < 0.01"
	                          " AND t.measured_by >= ?, COALESCE(t.measured_album_tracks, 0) FROM tracks t WHERE t.present = 1"
	                          " ORDER BY COALESCE(t.album, 0), t.alternate, t.disc, t.track, t.id");
	s.bind(1, kLoudnessMeter);
	while (s.step()) all.push_back({s.integer(0), s.integer(1), s.integer(2) != 0, s.integer(3) != 0, (int)s.integer(4)});
	std::vector<LoudnessJob> jobs;
	for (size_t from = 0; from < all.size();) {
		size_t to = from + 1;
		if (all[from].album != 0)
			while (to < all.size() && all[to].album == all[from].album && all[to].alternate == all[from].alternate) ++to;
		bool due = again;
		for (size_t i = from; i < to && !due; ++i) due = !all[i].measured || all[i].measured_with != (int)(to - from);
		if (due) {
			LoudnessJob job;
			job.album = all[from].album;
			for (size_t i = from; i < to; ++i) {
				TrackRow row;
				if (track(all[i].id, row)) job.tracks.push_back(std::move(row));
			}
			if (!job.tracks.empty()) jobs.push_back(std::move(job));
		}
		from = to;
	}
	return jobs;
}

void Library::store_loudness(const std::vector<TrackLoudness>& tracks, double album_lufs, double album_peak, int album_tracks) {
	const int64_t with = album_tracks >= 0 ? album_tracks : (int64_t)tracks.size();
	Together change(*this);
	Statement set = db_.prepare("UPDATE tracks SET measured_lufs = ?1, measured_peak = ?2, measured_seconds = CASE WHEN ?8 >= 0 THEN ?8 ELSE seconds END, measured_album_lufs = ?3,"
	                            " measured_album_peak = ?4, measured_album_tracks = ?5, measured_by = ?6 WHERE id = ?7");
	for (const TrackLoudness& t : tracks) {
		if (t.measured) set.bind(1, t.lufs).bind(2, t.peak);
		else set.bind_null(1).bind_null(2);
		set.bind(3, album_lufs).bind(4, album_peak).bind(5, with).bind(6, kLoudnessMeter).bind(7, t.track).bind(8, t.seconds).run();
	}
	change.done();
}

Library::LoudnessCount Library::loudness_count() {
	LoudnessCount count;
	Statement s = db_.prepare("SELECT COUNT(*), COALESCE(SUM(measured_lufs IS NOT NULL AND ABS(COALESCE(measured_seconds, -1) - seconds) < 0.01 AND measured_by >= ?), 0),"
	                          " COALESCE(SUM(measured_lufs IS NULL AND (track_gain IS NOT NULL OR album_gain IS NOT NULL)), 0) FROM tracks WHERE present = 1");
	s.bind(1, kLoudnessMeter);
	if (s.step()) {
		count.tracks = s.integer(0);
		count.measured = s.integer(1);
		count.from_tags = s.integer(2);
	}
	return count;
}

namespace {
// The order one sees when walking through the folders: a folder's own files first, then the folders inside it,
// each by name with its numbers as numbers ("2 - ..." before "10 - ..."). Of one file, its tracks as they come.
void in_folder_order(std::vector<TrackRow>& rows) {
	struct Key {
		std::vector<std::string> folders;
		std::string file;
		size_t at;
		bool operator<(const Key& o) const { return folders != o.folders ? folders < o.folders : file < o.file; }
	};
	std::vector<Key> keyed;
	keyed.reserve(rows.size());
	for (size_t i = 0; i < rows.size(); ++i) {
		Key key;
		key.at = i;
		const std::string& path = rows[i].path;
		size_t at = 0;
		for (size_t slash; (slash = path.find('/', at)) != std::string::npos; at = slash + 1) key.folders.push_back(sort_key(path.substr(at, slash - at)));
		key.file = sort_key(path.substr(at));
		keyed.push_back(std::move(key));
	}
	std::stable_sort(keyed.begin(), keyed.end());
	std::vector<TrackRow> out;
	out.reserve(rows.size());
	for (const Key& key : keyed) out.push_back(std::move(rows[key.at]));
	rows = std::move(out);
}
}  // namespace

std::vector<TrackRow> Library::tracks_under(int64_t root, const std::string& folder_in_root) {
	const std::string order = " AND t.present = 1 AND t.alternate = 0 ORDER BY f.folder, f.name, t.subtrack";
	std::vector<TrackRow> rows;
	if (folder_in_root.empty()) {
		Statement s = db_.prepare((std::string(kTrackSelect) + "WHERE f.root = ?" + order).c_str());
		s.bind(1, root);
		rows = track_rows(s);
	} else {
		Statement s = db_.prepare((std::string(kTrackSelect) + "WHERE f.root = ?1 AND (f.folder = ?2 OR f.folder LIKE ?3 ESCAPE '\\')" + order).c_str());
		s.bind(1, root).bind(2, folder_in_root).bind(3, like_literal(folder_in_root) + "/%");
		rows = track_rows(s);
	}
	in_folder_order(rows);
	return rows;
}

FolderListing Library::folder(int64_t root, const std::string& folder_in_root) {
	FolderListing out;
	std::set<std::string> inside;
	{
		Statement s = folder_in_root.empty() ? db_.prepare("SELECT DISTINCT folder FROM files WHERE root = ?1 AND missing_since IS NULL AND folder <> ''")
		                                     : db_.prepare("SELECT DISTINCT folder FROM files WHERE root = ?1 AND missing_since IS NULL AND folder LIKE ?2 ESCAPE '\\'");
		s.bind(1, root);
		if (!folder_in_root.empty()) s.bind(2, like_literal(folder_in_root) + "/%");
		const size_t skip = folder_in_root.empty() ? 0 : folder_in_root.size() + 1;
		while (s.step()) {
			const std::string below = s.text(0).substr(skip);
			inside.insert(below.substr(0, below.find('/')));
		}
	}
	out.folders.assign(inside.begin(), inside.end());
	std::sort(out.folders.begin(), out.folders.end(), [](const std::string& a, const std::string& b) { return sort_key(a) < sort_key(b); });
	const std::string sql = std::string(kTrackSelect) + "WHERE f.root = ? AND f.folder = ? AND t.present = 1 AND t.alternate = 0 ORDER BY f.name, t.subtrack";
	Statement s = db_.prepare(sql.c_str());
	s.bind(1, root).bind(2, folder_in_root);
	out.tracks = track_rows(s);
	in_folder_order(out.tracks);
	return out;
}

bool Library::any_tracks() {
	Statement any = db_.prepare("SELECT 1 FROM tracks WHERE present = 1 AND alternate = 0 LIMIT 1");
	return any.step();
}

LibrarySummary Library::summary() {
	LibrarySummary out;
	Statement tracks = db_.prepare("SELECT COUNT(*), TOTAL(seconds) FROM tracks WHERE present = 1 AND alternate = 0");
	tracks.step();
	out.tracks = tracks.integer(0);
	out.seconds = tracks.real(1);
	tracks.reset();
	Statement albums = db_.prepare("SELECT COUNT(*) FROM albums WHERE tracks > 0");
	albums.step();
	out.albums = albums.integer(0);
	albums.reset();
	{
		const auto families = editions();
		std::set<int64_t> counted;
		for (const auto& [album, e] : families) counted.insert(e.family);
		out.album_families = out.albums - (int64_t)families.size() + (int64_t)counted.size();
	}
	// One present credit establishes an album artist, regardless of how
	// many albums or tracks carry the same name.
	Statement artists = db_.prepare("SELECT COUNT(*) FROM people p WHERE EXISTS (SELECT 1 FROM credits c JOIN tracks t ON t.id = c.track"
	                                " WHERE c.person = p.id AND c.role = 2 AND t.present = 1 LIMIT 1)");
	artists.step();
	out.artists = artists.integer(0);
	artists.reset();
	Statement files = db_.prepare("SELECT COUNT(*), COALESCE(SUM(missing_since IS NOT NULL), 0), COALESCE(SUM(problem IS NOT NULL AND missing_since IS NULL), 0),"
	                              " COALESCE(SUM(CASE WHEN missing_since IS NULL THEN size ELSE 0 END), 0) FROM files");
	files.step();
	out.missing_files = files.integer(1);
	out.files = files.integer(0) - out.missing_files;
	out.unreadable_files = files.integer(2);
	out.bytes = files.integer(3);
	files.reset();
	Statement formats = db_.prepare("SELECT COALESCE(format, '?'), COUNT(*) FROM tracks WHERE present = 1 AND alternate = 0 GROUP BY format ORDER BY COUNT(*) DESC, format");
	while (formats.step()) out.formats.emplace_back(formats.text(0), formats.integer(1));
	formats.reset();
	Statement pictures = db_.prepare("SELECT COUNT(*) FROM albums WHERE tracks > 0 AND COALESCE(cover, '') = ''");
	pictures.step();
	out.albums_without_picture = pictures.integer(0);
	return out;
}

std::vector<std::pair<std::string, std::string>> Library::unreadable_files() {
	std::vector<std::pair<std::string, std::string>> out;
	Statement s = db_.prepare("SELECT r.path, f.path, f.problem FROM files f JOIN roots r ON r.id = f.root WHERE f.problem IS NOT NULL AND f.missing_since IS NULL ORDER BY r.path, f.path");
	while (s.step()) out.emplace_back((s.text(0) == "/" ? std::string() : s.text(0)) + "/" + s.text(1), s.text(2));
	return out;
}

std::vector<Library::GoneFile> Library::gone_files(size_t most) {
	std::vector<GoneFile> out;
	Statement s = db_.prepare("SELECT r.path, f.path, f.missing_since, (SELECT COUNT(*) FROM tracks t WHERE t.file = f.id AND t.aside = 0) FROM files f JOIN roots r ON r.id = f.root"
	                          " WHERE f.missing_since IS NOT NULL ORDER BY f.missing_since, r.path, f.path LIMIT ?");
	s.bind(1, (int64_t)most);
	while (s.step()) out.push_back({(s.text(0) == "/" ? std::string() : s.text(0)) + "/" + place_before(s.text(1)), s.integer(2), s.integer(3)});
	return out;
}

std::vector<AlbumRow> Library::albums_without_picture(size_t most) {
	std::vector<AlbumRow> out;
	Statement s = db_.prepare("SELECT id, title, COALESCE(artist, '') FROM albums WHERE tracks > 0 AND COALESCE(cover, '') = ''"
	                          " ORDER BY COALESCE(artist_sort, artist, ''), sort LIMIT ?");
	s.bind(1, (int64_t)most);
	while (s.step()) {
		AlbumRow a;
		a.id = s.integer(0);
		a.title = s.text(1);
		a.artist = s.text(2);
		out.push_back(std::move(a));
	}
	return out;
}

// --- What the listener does ----------------------------------------------------------------------

void Library::set_rating(int64_t track, int rating) {
	Statement s = db_.prepare("UPDATE tracks SET rating = ? WHERE id = ?");
	if (rating <= 0) s.bind_null(1);
	else s.bind(1, std::min(rating, 10));
	s.bind(2, track).run();
}

// --- Corrections ---------------------------------------------------------------------------------

namespace {

const char* const kCorrectable[] = {"title", "artist", "album", "albumartist", "composer", "genre", "date", "track", "disc"};


}  // namespace

bool Library::can_correct(std::string_view field) {
	return std::any_of(std::begin(kCorrectable), std::end(kCorrectable), [&](const char* known) { return field == known; });
}

std::set<std::string> Library::apply_corrections(int64_t track, Tags& t, int& guessed) {
	std::set<std::string> fields;
	Statement said = db_.prepare("SELECT field, value FROM track_edits WHERE track = ? AND substr(field, 1, 1) <> '?'");
	said.bind(1, track);
	while (said.step()) {
		const std::string field = said.text(0), value = said.text(1);
		fields.insert(field);
		if (field == "title") {
			t.title = value;
			t.title_sort.clear();
			guessed &= ~GuessedTitle;
		} else if (field == "artist") {
			t.artists = names_in(value);
			t.artist.clear();
			t.artist_sort.clear();
			guessed &= ~GuessedArtist;
		} else if (field == "album") {
			t.album = value;
			t.album_sort.clear();
			guessed &= ~GuessedAlbum;
		} else if (field == "albumartist") {
			t.album_artists = names_in(value);
			t.album_artist.clear();
			t.album_artist_sort.clear();
		} else if (field == "composer") {
			t.composers = names_in(value);
		} else if (field == "genre") {
			t.genres = names_in(value);
		} else if (field == "date") {
			t.date = value;
			guessed &= ~GuessedDate;
		} else if (field == "track") {
			t.track = std::max(0, std::atoi(value.c_str()));
			guessed &= ~GuessedTrack;
		} else if (field == "disc") {
			t.disc = std::max(0, std::atoi(value.c_str()));
		}
	}
	return fields;
}

// The track's file is read again by the next scan (which so brings the corrections to bear). Its time stays what
// it was, since by that it is known again under another name.
int Library::read_ratings_again() {
	db_.prepare("UPDATE files SET again = 1 WHERE id IN (SELECT file FROM tracks WHERE file_rating IS NULL AND aside = 0)").run();
	return (int)db_.changes();
}

int Library::ratings_unread() {
	Statement s = db_.prepare("SELECT COUNT(DISTINCT file) FROM tracks WHERE file_rating IS NULL AND aside = 0");
	return s.step() ? (int)s.integer(0) : 0;
}

void Library::read_again(int64_t track) { db_.prepare("UPDATE files SET again = 1 WHERE id = (SELECT file FROM tracks WHERE id = ?)").bind(1, track).run(); }

bool Library::correct(int64_t track, const std::string& field, const std::string& value_in) {
	if (!can_correct(field)) return false;
	{
		Statement there = db_.prepare("SELECT 1 FROM tracks WHERE id = ?");
		there.bind(1, track);
		if (!there.step()) return false;
	}
	std::string value = value_in;
	while (!value.empty() && std::isspace((unsigned char)value.back())) value.pop_back();
	size_t lead = 0;
	while (lead < value.size() && std::isspace((unsigned char)value[lead])) ++lead;
	value.erase(0, lead);
	Together change(*this);
	Statement was = db_.prepare("SELECT value FROM track_edits WHERE track = ? AND field = ?");
	was.bind(1, track).bind(2, field);
	if (was.step() && was.text(0) != value) take_back(track, field, was.text(0), false);
	was.reset();
	db_.prepare("INSERT INTO track_edits (track, field, value) VALUES (?1, ?2, ?3) ON CONFLICT (track, field) DO UPDATE SET value = ?3").bind(1, track).bind(2, field).bind(3, value).run();
	db_.prepare("DELETE FROM track_edits WHERE track = ? AND field = '?' || ?").bind(1, track).bind(2, field).run();      // said of what lies there now (typed_for_another)
	read_again(track);
	change.done();
	return true;
}

void Library::uncorrect(int64_t track, const std::string& field, bool written) {
	Together change(*this);
	for (const auto& [corrected, value] : corrections(track))
		if (field.empty() || corrected == field) take_back(track, corrected, value, written);
	if (field.empty()) db_.prepare("DELETE FROM track_edits WHERE track = ?").bind(1, track).run();
	else db_.prepare("DELETE FROM track_edits WHERE track = ?1 AND field IN (?2, '?' || ?2)").bind(1, track).bind(2, field).run();
	read_again(track);
	change.done();
}

void Library::file_says_name(int64_t track, const std::string& field, const std::string& value) {
	Together change(*this);
	Statement now = db_.prepare("SELECT value FROM track_edits WHERE track = ? AND field = ?");
	now.bind(1, track).bind(2, field);
	const bool as_written = now.step() && now.text(0) == value;
	now.reset();
	if (as_written) uncorrect(track, field, true);
	else read_again(track);
	change.done();
}

std::vector<std::pair<std::string, std::string>> Library::corrections(int64_t track) {
	std::vector<std::pair<std::string, std::string>> out;
	Statement said = db_.prepare("SELECT field, value FROM track_edits WHERE track = ? AND substr(field, 1, 1) <> '?' ORDER BY field");
	said.bind(1, track);
	while (said.step()) out.emplace_back(said.text(0), said.text(1));
	return out;
}

bool Library::correct_album(int64_t album, const std::string& field, const std::string& value) {
	if (!can_correct(field)) return false;
	std::vector<int64_t> tracks;
	{
		Statement of = db_.prepare("SELECT id FROM tracks WHERE album = ?");
		of.bind(1, album);
		while (of.step()) tracks.push_back(of.integer(0));
	}
	if (tracks.empty()) return false;
	Together change(*this);
	for (const int64_t track : tracks) correct(track, field, value);
	change.done();
	return true;
}

void Library::uncorrect_album(int64_t album, const std::string& field) {
	std::vector<int64_t> tracks;
	{
		Statement of = db_.prepare("SELECT id FROM tracks WHERE album = ?");
		of.bind(1, album);
		while (of.step()) tracks.push_back(of.integer(0));
	}
	Together change(*this);
	for (const int64_t track : tracks) uncorrect(track, field);
	change.done();
}

int Library::corrected_in_album(int64_t album) {
	Statement count = db_.prepare("SELECT count(DISTINCT e.track) FROM track_edits e JOIN tracks t ON t.id = e.track WHERE t.album = ?");
	count.bind(1, album);
	return count.step() ? (int)count.integer(0) : 0;
}

namespace {

// Where a file cannot take what is to be written into its tags, in words; "" where it can.
std::string why_file_not(const std::string& path, bool part, bool there) {
	std::string ending = path.size() >= 4 ? path.substr(path.size() - 4) : std::string();
	for (char& c : ending) c = (char)std::tolower((unsigned char)c);
	if (!there) return "the file is not there";
	if (ending == ".iso") return "a disc image is never written to";
	if (part) return "the file holds several tracks, and their names are not its own tags";
	return {};
}

}  // namespace

std::vector<Library::NamesWork> Library::names_work(int64_t album, int64_t track) {
	return files_work("t.id IN (SELECT track FROM track_edits)", album, track, [&](int64_t id, NamesWork& work) {
		std::set<std::string> of_another;
		Statement before = db_.prepare("SELECT substr(field, 2) FROM track_edits WHERE track = ? AND substr(field, 1, 1) = '?'");
		before.bind(1, id);
		while (before.step()) of_another.insert(before.text(0));
		std::string left;
		for (auto& [field, value] : corrections(id)) {
			if (!can_correct(field)) continue;                 // (not a name: a picture that was chosen)
			if (of_another.count(field)) left += (left.empty() ? "" : ", ") + field;
			else work.names.emplace_back(std::move(field), std::move(value));
		}
		if (!left.empty()) work.left = "what was put right here (" + left + ") was said of another recording, which lay under this name before: it is not written into this one unless it is put right once more";
	});
}

std::vector<Library::NamesWork> Library::ratings_work(int64_t album, int64_t track) {
	// Not a track without a rating here whose file was never read for one: "no rating" written
	// there would take away whatever rating the file may hold.
	return files_work("(t.rating IS NOT NULL OR t.file_rating IS NOT NULL) AND COALESCE(t.rating, 0) <> COALESCE(t.file_rating, -1)", album, track,
	                  [&](int64_t id, NamesWork& work) {
		Statement r = db_.prepare("SELECT COALESCE(rating, 0) FROM tracks WHERE id = ?");
		r.bind(1, id);
		if (r.step()) work.names.emplace_back("rating", std::to_string(r.integer(0)));
	});
}

void Library::file_written(int64_t file, int64_t size, int64_t mtime, const std::string& signature) {
	db_.prepare("UPDATE files SET size = ?, signature = ?, mtime = ?, again = 1 WHERE id = ?").bind(1, size).bind_or_null(2, signature).bind(3, mtime).bind(4, file).run();
}

void Library::file_says_rating(int64_t track, int rating) {
	db_.prepare("UPDATE tracks SET file_rating = ? WHERE id = ?").bind(1, (int64_t)std::clamp(rating, 0, 10)).bind(2, track).run();
}

namespace {

// The numbers as they go into the files: gains to a hundredth of a dB, peaks to six figures
// (ROUND in SQL rounds halves away from zero, as std::round does).
double gain_for_file(double lufs) { return std::round((kReferenceLufs - lufs) * 100.0) / 100.0; }
double peak_for_file(double peak) { return std::round(peak * 1e6) / 1e6; }

}  // namespace

std::pair<std::string, std::string> Library::composers_and_genres(int64_t track) {
	const auto all = [&](const char* sql) {
		std::string out;
		Statement rows = db_.prepare(sql);
		rows.bind(1, track);
		while (rows.step()) out += (out.empty() ? "" : "; ") + rows.text(0);
		return out;
	};
	return {all("SELECT p.name FROM credits c JOIN people p ON p.id = c.person WHERE c.track = ? AND c.role = 3 ORDER BY c.position"),
	        all("SELECT g.name FROM track_genres t JOIN genres g ON g.id = t.genre WHERE t.track = ? ORDER BY t.position")};
}

std::vector<Library::NamesWork> Library::loudness_tags_work(int64_t album, int64_t track) {
	// Measured, and the measurement still fits: the track is as long as it was, and its album
	// was measured with the tracks it has now (Library::loudness_work's own rule).
	const std::string ref = plain_number(kReferenceLufs);
	const auto believed = [&](const std::string& lufs) {
		return "ROUND(" + ref + " - " + lufs + ", 2) BETWEEN " + plain_number(kLeastGain) + " AND " + plain_number(kMostGain);
	};
	const std::string which =
	    "t.bits <> 1 AND t.measured_lufs > -100 AND ABS(COALESCE(t.measured_seconds, -1) - t.seconds) < 0.01 AND t.measured_by >= " + std::to_string(kLoudnessMeter) +
	    " AND (COALESCE(t.album, 0) = 0 OR (t.measured_album_lufs > -100 AND t.measured_album_tracks ="
	    " (SELECT count(*) FROM tracks x WHERE x.album = t.album AND x.alternate = t.alternate AND x.present = 1)))"
	    // ... and the file does not say it (an Opus file keeps no peaks, and its gains in 1/256 dB).
	    // A gain no reader believes (level.h: a track of near silence) is not written: then the album's
	    // alone are, and that is not looked for again.
	    " AND ((" + believed("t.measured_lufs") + " AND (t.track_gain IS NULL OR ABS(t.track_gain - ROUND(" + ref + " - t.measured_lufs, 2)) > 0.004"
	    " OR (t.format <> 'Opus' AND (t.track_peak IS NULL OR ABS(t.track_peak - ROUND(t.measured_peak, 6)) > 0.0000006))))"
	    " OR (COALESCE(t.album, 0) <> 0 AND " + believed("t.measured_album_lufs") + " AND (t.album_gain IS NULL OR ABS(t.album_gain - ROUND(" + ref + " - t.measured_album_lufs, 2)) > 0.004"
	    " OR (t.format <> 'Opus' AND (t.album_peak IS NULL OR ABS(t.album_peak - ROUND(t.measured_album_peak, 6)) > 0.0000006)))))";
	return files_work(which.c_str(), album, track, [&](int64_t id, NamesWork& work) {
		Statement r = db_.prepare("SELECT measured_lufs, measured_peak, COALESCE(album, 0), measured_album_lufs, measured_album_peak FROM tracks WHERE id = ?");
		r.bind(1, id);
		if (!r.step()) return;
		if (believable_gain(gain_for_file(r.real(0)))) {
			work.names.emplace_back("track_gain", plain_number(gain_for_file(r.real(0)), 2));
			work.names.emplace_back("track_peak", plain_number(peak_for_file(r.real(1)), 6));
		}
		if (r.integer(2) != 0 && believable_gain(gain_for_file(r.real(3)))) {
			work.names.emplace_back("album_gain", plain_number(gain_for_file(r.real(3)), 2));
			work.names.emplace_back("album_peak", plain_number(peak_for_file(r.real(4)), 6));
		}
	});
}

void Library::file_says_loudness(int64_t track, const std::string& field, double value) {
	const char* column = field == "track_gain" ? "track_gain" : field == "track_peak" ? "track_peak" : field == "album_gain" ? "album_gain" : field == "album_peak" ? "album_peak" : nullptr;
	if (!column) return;
	db_.prepare("UPDATE tracks SET " + std::string(column) + " = ? WHERE id = ?").bind(1, value).bind(2, track).run();
}

std::vector<Library::NamesWork> Library::files_work(const char* which, int64_t album, int64_t track, const std::function<void(int64_t, NamesWork&)>& add) {
	struct Found {
		int64_t track = 0, file = 0, size = 0, mtime = 0;
		std::string path, signature;
		bool part = false, there = true;
	};
	std::vector<Found> found;
	{
		Statement rows = db_.prepare(
			"SELECT t.id, f.id, (CASE WHEN r.path = '/' THEN '' ELSE r.path END) || '/', t.subtrack, t.part_from, t.part_to, t.present,"
			" f.missing_since IS NULL, (SELECT count(*) FROM tracks x WHERE x.file = f.id AND x.aside = 0), f.size, f.mtime, COALESCE(f.signature, ''), f.path"
			" FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root"
			" WHERE " + std::string(which) + " AND (t.aside = 0 OR (f.problem IS NOT NULL AND NOT EXISTS (SELECT 1 FROM tracks x WHERE x.file = f.id AND x.aside = 0))) AND (?1 = 0 OR t.album = ?1) AND (?2 = 0 OR t.id = ?2) ORDER BY 3, f.path, f.id, t.id");
		rows.bind(1, album).bind(2, track);
		while (rows.step()) {
			Found f;
			f.track = rows.integer(0);
			f.file = rows.integer(1);
			f.path = rows.text(2) + place_before(rows.text(12));
			f.part = rows.integer(3) >= 0 || rows.real(4) > 0 || rows.real(5) > 0 || rows.integer(8) > 1;
			f.there = rows.integer(6) != 0 && rows.integer(7) != 0;
			f.size = rows.integer(9);
			f.mtime = rows.integer(10);
			f.signature = rows.text(11);
			found.push_back(std::move(f));
		}
	}
	std::vector<NamesWork> out;
	int64_t last = 0;
	for (const Found& f : found) {
		if (out.empty() || f.file != last) {
			out.emplace_back();
			out.back().path = f.path;
			out.back().file = last = f.file;
			out.back().size = f.size;
			out.back().mtime = f.mtime;
			out.back().signature = f.signature;
		}
		NamesWork& work = out.back();
		work.tracks.push_back(f.track);
		if (const std::string why = why_file_not(f.path, f.part, f.there); !why.empty()) work.why_not = why;
		else add(f.track, work);
	}
	return out;
}

bool Library::set_album_picture(int64_t album, const std::string& image_path) {
	std::vector<int64_t> tracks;
	{
		Statement of = db_.prepare("SELECT id FROM tracks WHERE album = ?");
		of.bind(1, album);
		while (of.step()) tracks.push_back(of.integer(0));
	}
	if (tracks.empty()) return false;
	Together change(*this);
	for (const int64_t track : tracks) {
		if (image_path.empty()) db_.prepare("DELETE FROM track_edits WHERE track = ? AND field = 'picture'").bind(1, track).run();
		else db_.prepare("INSERT INTO track_edits (track, field, value) VALUES (?1, 'picture', ?2) ON CONFLICT (track, field) DO UPDATE SET value = ?2").bind(1, track).bind(2, image_path).run();
		read_again(track);
	}
	change.done();
	return true;
}

std::string Library::album_picture(int64_t album) {
	Statement chosen = db_.prepare("SELECT e.value FROM track_edits e JOIN tracks t ON t.id = e.track WHERE t.album = ? AND e.field = 'picture' AND e.value <> '' ORDER BY t.disc, t.track LIMIT 1");
	chosen.bind(1, album);
	return chosen.step() ? chosen.text(0) : std::string();
}

int64_t Library::size_of(const std::string& path) {
	Statement s = db_.prepare("SELECT size FROM files WHERE root = ? AND path = ?");
	for (const Root& root : roots()) {
		const std::string base = root.path == "/" ? std::string() : root.path;
		if (path.size() <= base.size() + 1 || !path.starts_with(base) || path[base.size()] != '/') continue;
		s.bind(1, root.id).bind(2, std::string_view(path).substr(base.size() + 1));
		const int64_t size = s.step() ? s.integer(0) : 0;
		s.reset();
		if (size > 0) return size;
	}
	return 0;
}

std::string Library::signature_of(int64_t track) {
	Statement file = db_.prepare("SELECT f.signature FROM files f JOIN tracks t ON t.file = f.id WHERE t.id = ?");
	file.bind(1, track);
	return file.step() ? file.text(0) : std::string();
}

std::vector<std::string> Library::genres_of(int64_t track) {
	std::vector<std::string> out;
	Statement names = db_.prepare("SELECT g.name FROM track_genres x JOIN genres g ON g.id = x.genre WHERE x.track = ? ORDER BY x.position");
	names.bind(1, track);
	while (names.step()) out.push_back(names.text(0));
	return out;
}

std::vector<std::string> Library::people_of(int64_t track, Role role) {
	std::vector<std::string> out;
	Statement names = db_.prepare("SELECT p.name FROM credits c JOIN people p ON p.id = c.person WHERE c.track = ? AND c.role = ? ORDER BY c.position");
	names.bind(1, track).bind(2, (int)role);
	while (names.step()) out.push_back(names.text(0));
	return out;
}

void Library::count_play(int64_t track) { db_.prepare("UPDATE tracks SET play_count = play_count + 1, last_played = ? WHERE id = ?").bind(1, now()).bind(2, track).run(); }
void Library::count_skip(int64_t track) { db_.prepare("UPDATE tracks SET skip_count = skip_count + 1 WHERE id = ?").bind(1, track).run(); }

double going_on_from(double left_at, double duration, bool ended, bool talk) {
	if (ended || !(duration >= (talk ? kGoOnFromTalk : kGoOnFrom))) return 0;
	if (!(left_at >= kGoOnMargin) || left_at > duration - kGoOnMargin) return 0;
	return left_at;
}

void Library::note_left(int64_t track, double left_at, double duration, bool ended) {
	if (track <= 0) return;
	// Talk: an audiobook's file, or a genre that says so (genres are kept folded: "Hörbuch" is
	// "horbuch").
	Statement talk = db_.prepare(
		"SELECT 1 FROM tracks t JOIN files f ON f.id = t.file WHERE t.id = ? AND (f.path LIKE '%.m4b' OR EXISTS (SELECT 1 FROM track_genres g JOIN genres n ON n.id = g.genre"
		" WHERE g.track = t.id AND (n.key LIKE '%audiobook%' OR n.key LIKE '%audio book%' OR n.key LIKE '%podcast%' OR n.key LIKE '%speech%' OR n.key LIKE '%spoken%'"
		" OR n.key LIKE '%horbuch%' OR n.key LIKE '%horspiel%')))");
	talk.bind(1, track);
	const double at = going_on_from(left_at, duration, ended, talk.step());
	if (at > 0) db_.prepare("INSERT OR REPLACE INTO left_off (track, seconds, at) VALUES (?, ?, ?)").bind(1, track).bind(2, at).bind(3, now()).run();
	else db_.prepare("DELETE FROM left_off WHERE track = ?").bind(1, track).run();
}

double Library::left_off(int64_t track) {
	Statement s = db_.prepare("SELECT seconds FROM left_off WHERE track = ?");
	s.bind(1, track);
	return s.step() ? s.real(0) : 0;
}

std::vector<std::pair<TrackRow, double>> Library::left_off_tracks(int limit) {
	std::vector<int64_t> ids;
	std::vector<double> places;
	// (CROSS: from the few places kept, not from every track there is.)
	Statement s = db_.prepare("SELECT l.track, l.seconds FROM left_off l CROSS JOIN tracks t ON t.id = l.track WHERE t.present = 1 ORDER BY l.at DESC, l.track LIMIT ?");
	s.bind(1, (int64_t)std::max(limit, 0));
	while (s.step()) {
		ids.push_back(s.integer(0));
		places.push_back(s.real(1));
	}
	std::vector<std::pair<TrackRow, double>> out;
	const std::vector<TrackRow> rows = tracks(ids);
	for (size_t i = 0; i < ids.size(); ++i)
		for (const TrackRow& t : rows)
			if (t.id == ids[i]) {
				out.emplace_back(t, places[i]);
				break;
			}
	return out;
}

std::vector<AlbumRow> Library::albums_played_lately(int limit) {
	std::vector<AlbumRow> out;
	Statement s = db_.prepare("SELECT album, MAX(last_played) AS latest FROM tracks WHERE present = 1 AND album IS NOT NULL AND last_played > 0"
	                          " GROUP BY album ORDER BY latest DESC, album LIMIT ?");
	s.bind(1, (int64_t)std::max(limit, 0));
	while (s.step()) {
		AlbumRow a;
		if (album(s.integer(0), a)) out.push_back(std::move(a));
	}
	return out;
}

}  // namespace arietta
