// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The music library: what the scanner found in the listener's folders, kept in an SQLite file,
// and the questions a player asks of it (albums, artists, the tracks of an album, search).
//
// How things hang together:
// - A *file* is a file on disk under one of the library's folders ("roots"). A *track* is what
//   can be played: the file itself, or one track of one area of a disc image.
// - An *album* is made of the tracks that name the same album, by the same album artist, in the
//   same folder. Folders for the discs of a set ("CD1", "Album (Disc 2)") count as one folder, and
//   "(Disc 2)" at the end of an album's title is read as the disc's number. The same album in two
//   folders (a second edition, another format) is two albums.
// - *People* are told apart by their folded names (see text.h): "Björk" and "BJORK" are one
//   person. A track credits people in roles: artist, album artist, composer and so on.
// - Ratings and play counts belong to tracks. A track keeps its identity when its file is tagged
//   anew, renamed or moved (the scanner sees to that), so they are not lost.
// - Files that are gone are kept for a while, marked missing and left out of every list: a drive
//   that is not plugged in must not empty the library.
//
// One Library object is for one thread at a time.
#include <cstdint>
#include <functional>
#include <memory>
#include <array>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/source.h"
#include "library/db.h"
#include "library/query.h"
#include "library/tags.h"

namespace arietta {

// What the scanner learned about one track of a file.
struct TrackRecord {
	int subtrack = -1;                 // a track inside a disc image, counted from 0; -1: the file is the track
	int area = 0;                      // disc image: 0 = the stereo area, 1 = the multichannel area
	bool alternate = false;            // the same music as another track of this file in another form
	                                   // (the multichannel area of a disc that has a stereo area too)
	Tags tags;
	FileAudio audio;
	std::string isrc;
	// A part of the file only, in seconds (a track of a cue sheet; `subtrack` counts them). to = 0: to the end.
	double from = 0, to = 0;
};

// What the scanner learned about one file.
struct FileRecord {
	int64_t size = 0, mtime = 0;
	std::string problem;               // why nothing could be read; empty if it could
	bool has_picture = false;
	std::string signature;             // file_signature(): what its bytes are, to know it again elsewhere
	std::vector<TrackRecord> tracks;   // one for an ordinary file, one per track and area for a disc image
};

enum class Role { Artist = 1, AlbumArtist = 2, Composer = 3, Conductor = 4, Lyricist = 5, Performer = 6 };

struct AlbumRow {
	int64_t id = 0;
	std::string title, artist;         // the artist as one line: the album artist, the artist all tracks share, or "Various Artists"
	std::string date, original_date;
	int year = 0;
	int tracks = 0, discs = 0;
	double seconds = 0;
	std::string format;                // "FLAC 24/96", "DSD64", "MP3"; "mixed" if the tracks differ
	int channels = 0;                  // the most any form of the album has (6 for a disc with a 5.1 area)
	bool compilation = false;
	std::string label, catalog_number;
	int64_t added = 0;
	// The album's picture: an image file in its folder, or the audio file that carries one inside
	// (`cover_embedded`). Empty: none was found. load_cover() in cover.h reads it.
	std::string cover;
	bool cover_embedded = false;
	int64_t cover_mark = 0;   // the picture's file, its size and time as one number: another picture under the same name has another
	// Editions (Library::group_editions): how many albums its family has, itself too (0: it is in
	// none), and whether it is the one shown for the family where editions are shown together.
	int editions = 0;
	bool preferred_edition = false;
};

struct TrackRow {
	int64_t id = 0, album_id = 0;
	std::string path;                  // the file, as a full path
	int subtrack = -1, area = 0;
	double from = 0, to = 0;           // a part of the file only (a track of a cue sheet); to = 0: to its end
	bool alternate = false;
	std::string title, artist, album, album_artist;
	int disc = 0, track = 0;
	std::string disc_subtitle, work, movement;
	int movement_number = 0;
	std::string date;
	double seconds = 0;
	std::string format;                // the kind of file: "FLAC", "DSF" ...
	int rate = 0, channels = 0, bits = 0, kbps = 0;
	bool lossless = false;
	int rating = 0;                    // 1 to 10, in half stars; 0: not rated
	int play_count = 0, skip_count = 0;
	int64_t last_played = 0, added = 0;
	int guessed = 0;                   // which of title, artist, album, date and track number come from the file's name and folder
	                                   // and not from its tags (GuessedField bits, guess.h)
	bool present = true;               // its file is there (the lists leave out what is not; a playlist shows it as missing)
	// How loud it and its album are: measured by Arietta (`measured`), or as the file's tags say.
	LoudnessValues loudness;
	bool measured = false;
	std::string note;                  // the listener's own words about it (notes.cpp); empty: none

	// What to hand to the player.
	TrackRef ref() const;
	std::string format_label() const;  // "FLAC 24/96", "DSD64", "MP3 320k"
};

// Classical music: one recording of a work, the tracks of one album that are part of it.
struct WorkRecording {
	int64_t album = 0;
	std::string album_title;
	std::string performers;            // who plays it: the tracks' artists, else the album's (the composer left out)
	int year = 0;
	std::vector<int64_t> tracks;       // in the order of their movements
	double seconds = 0;
};
struct WorkRow {
	std::string title;                 // empty: the composer's pieces that name no work
	std::vector<WorkRecording> recordings;
};

struct PersonRow {
	int64_t id = 0;
	std::string name;
	int albums = 0, tracks = 0;
};

struct GenreRow {
	int64_t id = 0;
	std::string name;
	int albums = 0, tracks = 0;
};

struct AlbumQuery {
	int64_t person = 0;                // only albums this person is credited on ...
	Role role = Role::AlbumArtist;     // ... in this role
	int64_t genre = 0;
	int year_from = 0, year_to = 0;
	// Played: the latest play of any of its tracks; Plays: their plays together; Rating: the mean
	// of its tracks' ratings, of those that have one; Random: by `seed`, the same for the same seed.
	enum class Order { Artist, Title, Year, Added, Played, Plays, Length, Tracks, Format, Rating, Random } order = Order::Artist;
	bool descending = false;
	int limit = 0, offset = 0;         // limit 0: all
	bool pictured = false;             // only albums that have a picture
	// Only albums with a track this rule finds (its order and limit are of no matter here): what
	// the choices above the albums narrow them to (browse_rule).
	const TrackQuery* having = nullptr;
	uint32_t seed = 0;
	// The editions of a family as one: of the albums found, the one the listener prefers (or the
	// first in the order) at the place of the first, the others left out.
	bool editions_together = false;
};

struct SearchResult {
	std::vector<PersonRow> people;
	std::vector<AlbumRow> albums;
	std::vector<TrackRow> tracks;
};

struct FolderListing {
	std::vector<std::string> folders;  // the names of the folders inside
	std::vector<TrackRow> tracks;      // the tracks of the files directly in it, in order of file name
};

// A station of internet radio the listener keeps (radio.h for what a station is).
struct StationRow {
	int64_t id = 0;
	std::string name, url;
	std::string homepage, genre, country;
	std::string source;                // where it was found ("radio-browser:<id>"); empty: given by the listener
	int64_t added = 0, last_played = 0;
	int plays = 0;
};

struct PlaylistRow {
	int64_t id = 0;
	std::string name;
	int entries = 0;
	double seconds = 0;
	int64_t changed = 0;
	// A playlist that keeps itself: its rule (query.h). Its entries are whatever the rule
	// finds at the moment of asking; nothing is put into it or taken out by hand.
	bool smart = false;
	std::string rule;
	std::string rule_problem;          // why the rule finds nothing, if it cannot be read (a rule from a newer Arietta)
	// A playlist found in a music folder: its entries are what the file says (the scanner reads
	// it again when it changes), and it is changed only by changing the file.
	bool found = false;
	std::string file;                  // the file, as a full path
};

// One line of a playlist.
struct PlaylistEntry {
	int64_t id = 0;                    // the entry's own: a track can be in a playlist more than once
	bool in_library = false;           // `track` is the library's; otherwise it holds what was noted when the entry was made
	                                   // (the file, which part of it, title, artist, album, length)
	bool there = true;                 // its file is there
	bool taken = false;                // it is not, and another song lies at its path now
	TrackRow track;
};

// What to put into a playlist: a track of the library, or a file by its name (looked for in the
// library first; a file the library does not hold can be in a playlist all the same).
struct PlaylistAddition {
	int64_t track = 0;
	TrackRef ref;
	std::string title, artist, album;
	double seconds = 0;
};

struct LibrarySummary {
	int64_t tracks = 0, albums = 0, artists = 0, files = 0, missing_files = 0, unreadable_files = 0;
	int64_t albums_without_picture = 0;
	int64_t album_families = 0;        // albums counted with the editions of each family as one
	double seconds = 0;
	int64_t bytes = 0;
	std::vector<std::pair<std::string, int64_t>> formats;      // kind of file and number of tracks, most first
};

struct PlayerRecord;

// What taking in another player's record does (or did): see Library::import_player.
struct ImportReport {
	std::string player;                // "Strawberry"
	int tracks = 0;                    // files the record names
	int matched = 0;                   // found among the library's tracks
	int unmatched = 0;                 // not found (the library does not hold them, or holds them elsewhere)
	int unclear = 0;                   // a file of several tracks, and which one is not clear
	int ratings = 0;                   // ratings given to tracks that had none
	int ratings_kept = 0;              // tracks rated here otherwise: the library's rating stays
	int64_t plays = 0, skips = 0;      // added to the library's counts
	int last_played = 0;               // tracks whose last play is later by the record
	std::vector<std::pair<std::string, int>> playlists;   // made: name and entries
	std::vector<std::string> playlists_there;             // a playlist of that name is there: left alone
	int entries_left_out = 0;          // playlist entries not found in the library
	int left_out = 0;                  // entries of the record that are no file (streams, podcasts)
	std::vector<std::string> unmatched_examples;          // a few paths that were not found
};

// Where a track goes on from when the listener starts it by itself again, having left it at
// `left_at`: there, if it is long (twenty minutes or more; five for talk: an audiobook, a podcast,
// speech) and that was more than half a minute into it and more than half a minute before its
// end; otherwise from its beginning (0). A track that comes up by playing on, after the one
// before, always plays from its beginning: going on in the middle of a long work in an album
// played in order would be wrong.
constexpr double kGoOnFrom = 20 * 60, kGoOnFromTalk = 5 * 60, kGoOnMargin = 30;
double going_on_from(double left_at, double duration, bool ended, bool talk);

// Whether a genre's folded name (text.h) names classical music (Library::classical_composers).
bool classical_genre_key(const std::string& key);

class Library {
public:
	// Opens the library file, making or updating it as needed. ":memory:" keeps it in memory.
	explicit Library(const std::string& db_path);
	~Library();

	// --- Folders ---------------------------------------------------------------------------------
	struct Root {
		int64_t id = 0;
		std::string path;
		int64_t last_scan = 0;
	};
	int64_t add_root(const std::string& path);           // the id; the same id if it is there already
	std::vector<Root> roots();
	void remove_root(int64_t id);                         // with everything known about its files
	// A library folder found again in another place (a drive mounted elsewhere, a collection
	// copied to a new disk): what the library knows of its files, by their paths inside it, and how
	// many of them match the stored signatures at `to`. Only looks (`cancelled` is asked
	// between files); relocate_root() moves it.
	struct Relocation {
		int64_t root = 0;
		std::string to;
		std::vector<int64_t> reread;                      // changed or unverified file IDs
		int64_t known = 0;                                // files known in the folder
		int64_t there = 0;                                // at the same place inside `to`, matching signature
		int64_t not_there = 0;                            // marked missing by the next scan
		std::vector<std::string> not_there_first;         // the first few of those, inside the folder
		bool cancelled = false;
	};
	Relocation look_at_relocation(int64_t root, const std::string& to, const std::function<bool()>& cancelled = {});
	// The folder is at `to` from now on, with everything the library knows of it (ratings, counts,
	// corrections, listens, places in playlists: all by track); also the full paths kept for a
	// playlist's entries and an album's picture. False where `to` is a library folder already.
	// Scan afterwards: the scan reads what changed and marks what is not there.
	bool relocate_root(const Relocation& preview);
	// Includes missing tracks and alternate areas, whose saved lyrics follow a move too.
	std::vector<TrackRef> refs_in_root(int64_t root);
	int64_t tracks_in_root(int64_t id);                   // what remove_root() would take with it
	// How many of those hold something of the listener's that reading the files again does not bring
	// back: a rating the file does not hold, plays, a note, a correction, a place, an edition grouped.
	int64_t tracks_of_ones_own(int64_t root);

	// --- For the scanner -------------------------------------------------------------------------
	struct KnownFile {
		int64_t id = 0, size = 0, mtime = 0;
		bool missing = false;
		std::string fingerprint;                          // see fingerprint()
		std::string signature;                            // file_signature() when it was read; empty if read before there were any
		int64_t came = 0, added = 0;                      // by which scan, and when (came_later)
		bool again = false;                               // to be read again whatever its size and time say
		bool shut = false;                                // changed and could not be opened since: what is known of it is of before
		bool unread = false;                              // opened, and not to be read: `size` and `mtime` are of that, `signature` and `fingerprint` of before
	};
	// Every file known under a root, by its path inside the root.
	std::unordered_map<std::string, KnownFile> known_files(int64_t root);
	// Writes what was read from a file: new, or in place of what was known. Tracks keep their
	// identity (and with it ratings and play counts).
	void store(int64_t root, const std::string& path_in_root, const FileRecord& record);
	// A known file was found again under another name or in another place.
	void move_file(int64_t file, int64_t root, const std::string& path_in_root);
	// The same for several at once, which may have changed places among themselves; each is to be read again.
	struct Place {
		int64_t file = 0, root = 0;
		std::string path;              // inside the root
	};
	// `displaced`: files whose place one of these takes and that were found nowhere. They are missing from now on, under
	// a path no scan can meet (walk_folders leaves names with a dot in front alone): whatever is put under their old name,
	// or under the one that came free, is another file.
	void rearrange_files(const std::vector<Place>& places, const std::vector<int64_t>& displaced = {});
	static std::string place_before(const std::string& path_in_root);      // where such a file was; any other path as it is
	// Whether a file's names would be others there: where its tags do not say everything, its folder
	// and its own name do (guess.h), so moving it is not enough and it is to be read again.
	bool called_otherwise_at(int64_t file, const std::string& path_in_root);
	void mark_missing(int64_t file);
	void mark_present(int64_t file);
	// A known file changed and could not be opened: what is known of it stays, and it is named among
	// the unreadable ones until it is read or found as it was.
	void mark_shut(int64_t root, const std::string& path_in_root, const std::string& problem);
	void mark_as_it_was(int64_t file);
	bool has_older_signatures();                       // of a kind before today's (file_signature.h)
	std::unordered_map<int64_t, double> lengths_of_files();       // in seconds, by the file: all of its tracks
	// A signature of today's kind, made of a file that is as it was when it was read.
	void sign_anew(int64_t file, const std::string& signature);
	void read_file_again(int64_t file);                       // at the next scan, whatever its size and time say
	void forget_file(int64_t file);                       // with all that is known of it
	// The files that are there, of any of these sizes or fingerprints (all of them where neither is given).
	struct FileThere {
		int64_t id = 0, size = 0, mtime = 0;
		int64_t root = 0;
		std::string inside, name;                         // inside the root; the file's name
		std::string fingerprint, signature;
		int64_t came = 0, added = 0;
		bool unread = false;                              // it could not be read, or opened: what it holds is not known
	};
	std::vector<FileThere> files_like(const std::unordered_set<int64_t>& sizes, const std::unordered_set<std::string>& fingerprints, const std::unordered_set<std::string>& signatures = {});
	// What a file says of its music, by its own tags and not by what the listener put right: folded, and empty where
	// that is not known; how long it is (a file of several tracks: all of them), and in which form.
	struct FileSaid {
		double seconds = 0;
		int rate = 0, channels = 0;
		std::string title, artist, album;
		// The same sound for all that can be heard of it: as long to the fiftieth of a second. Tags do not change that, another rip mostly does.
		bool as_long(const FileSaid& other) const;
		// Both have a title, or an artist, and those are not two spellings of one.
		bool called_otherwise(const FileSaid& other) const;
		// Another song, and not a better file of the same: both name title and artist, and those are not two spellings of
		// one; and their lengths are further apart than two masterings of a song are.
		bool another_song(const FileSaid& other) const;
	};
	static FileSaid what_it_says(const FileRecord& record);
	FileSaid what_it_said(int64_t file);                  // when it was read last
	// Another recording lies under a known file's name now and goes on as it. What the listener put right for the one
	// before stays, and is not written into this one unless they say it anew. `of_its_album`: only what says which album
	// a track is of, and where on it.
	void typed_for_another(int64_t file, bool of_its_album = false);
	// A file that went was copied before (a move to another disk, with a scan between the copy and
	// the delete), and the copy became a file of its own, `there`. What the listener made of the
	// gone file's tracks goes over to the copy's: ratings, notes, corrections, places in playlists,
	// listens, and the plays of both together; the gone file is forgotten. Not where the listener
	// said different things of the two (said_otherwise): then nothing changes and 0 comes back, else the
	// file that is there now (a copy that was never read is the gone one, moved). It may
	// have to be read again (`read_again`), which brings corrections to bear.
	// `on_another_album`: the same recording, which is of another album there. What was said of the gone file's place on
	// its album does not go over.
	int64_t take_over(int64_t gone, int64_t there, bool& read_again, bool on_another_album = false);
	bool said_otherwise(int64_t gone, int64_t there);
	bool said_something(int64_t file);                    // the listener, of any of its tracks (or did: played it, put it into a playlist)
	// The image files the scanner saw in a root's folders (all of them: this replaces what was known).
	struct FolderImage {
		std::string folder, name;                         // the folder inside the root, and the file's name
		int64_t size = 0;
		int64_t mtime = 0;                                // as std::filesystem counts it
	};
	void set_folder_images(int64_t root, const std::vector<FolderImage>& images);
	// Documents beside the music (PDF: a booklet, a store's digital booklet), noted as pictures are.
	void set_folder_documents(int64_t root, const std::vector<FolderImage>& documents);
	// An album's booklets: documents in the folders of its tracks, or below the one above all of
	// them where no other album's music is; whole paths, booklets by name first, 20 at most.
	std::vector<std::string> booklets_of(int64_t album);

	// Editions of one album (a CD and an SACD of it, a remaster, a release in higher resolution):
	// albums the listener groups as one family, each still an album of its own with its tracks,
	// names and counts. Kept by the albums' tracks, so a family outlives a new name for an album
	// and every scan. Never made from names alone: release_group_editions() offers the albums whose
	// files name the same MusicBrainz release group, for the listener to group or not.
	void group_editions(int64_t album, int64_t with);   // `with` joins `album`'s family (a new one, or both families become one)
	void ungroup_edition(int64_t album);                // out of its family; a family left with one album is none
	void prefer_edition(int64_t album);                 // the one shown for its family where editions are shown together
	std::vector<AlbumRow> editions_of(int64_t album);   // the others of its family, by year
	std::vector<AlbumRow> release_group_editions(int64_t album);   // not of its family, of the same release group
	struct EditionOf {
		int64_t family = 0;
		bool preferred = false;
		int albums = 0;                                 // in the family
	};
	std::unordered_map<int64_t, EditionOf> editions();  // every album that is in a family
	// Chooses every album's picture anew from the images known and the pictures inside the files;
	// with `only`, the pictures of those albums.
	void refresh_covers(const std::vector<int64_t>* only = nullptr);
	// Notes the sets of discs whose tracks do not say which disc they are on, though their folders do, for
	// finish_changes to put right: a library read by an Arietta that did not ask the folders holds
	// such, and their files do not change. Hardly any are left to note once that has been done.
	void look_at_disc_folders();
	// The same for names the listener put right in nothing but capitals or accents, which an Arietta before
	// took and did not show in the lists of albums, people and genres.
	void look_at_corrections();
	// The files of tracks whose artist is not among the people are read again at this scan (up to 0.6.5 a name
	// made of signs alone, "!!!", was nobody's).
	void reread_without_artist();
	// To be called when a round of changes is done: brings albums up to date and removes what
	// nothing refers to any more. `forget_missing_after` seconds, files that stayed away are
	// dropped; a negative number drops none (in the middle of a scan, a file that seems gone may
	// yet be found elsewhere), and so does `away` for a file it says yes to (its library folder and
	// the folder in it); those in `keep` stay as well. Returns the albums that were put together anew.
	std::vector<int64_t> finish_changes(int64_t forget_missing_after = 30 * 86400, const std::function<bool(const std::string&, const std::string&)>& away = {},
	                                    const std::unordered_set<int64_t>& keep = {});
	void scanned(int64_t root);
	// A scan of the folders begins, and has got to its end: files stored in between came with it.
	void begin_scan();
	void end_scan();
	void came_now(int64_t file);
	// What identifies the music of a file that has gone missing, to recognise it elsewhere.
	struct MissingFile {
		int64_t id = 0, size = 0, mtime = 0;
		std::string name;                                 // the file's name without folders
		int64_t root = 0;
		std::string folder;                               // inside the root; "" for the root itself
		std::string fingerprint;                          // from tags and length; empty if there is too little to tell
		std::string signature;                            // file_signature() when it was read; empty if read before there were any
		int64_t came = 0, added = 0;                      // as KnownFile
		bool again = false;
	};
	std::vector<MissingFile> missing_files();
	// Sizes and times that files of different bytes share (whether they are there or gone): by those alone
	// nobody can say that such a file is still the one it was.
	std::set<std::pair<int64_t, int64_t>> sizes_and_times_of_several();
	// When the last scan began that looked at everything in a folder (0: not known); and whether one since could not (`whole` false).
	int64_t looked_at(int64_t root);
	void set_looked_at(int64_t root, int64_t when, bool whole = true);
	bool partly_looked_at(int64_t root);
	// Folders inside a library folder, by their path in it, on which another disk was mounted when a scan last saw them: what
	// is in one that is not there now is away with its disk, and not deleted. (Only those that files of the library lie in are kept.)
	std::set<std::string> disks_in(int64_t root);
	void set_disks_in(int64_t root, const std::set<std::string>& folders);
	static std::string fingerprint(const FileRecord& record);

	// Several changes as one step (much faster, and all or nothing); begin() inside begin() is
	// part of the outer change. Use Together rather than these two by hand: a statement that
	// throws between them would leave the change open.
	void begin();
	void commit();
	// Several statements that go into the library together or not at all: begin() as it is made,
	// done() commits. Left without done() (a statement threw), everything since it was made is
	// undone and the connection is as it was before it. Inside another change it cannot be undone
	// by itself: it spoils the outer one, whose done() then undoes all of it and throws DbError.
	class Together {
	public:
		explicit Together(Library& library);
		~Together();
		Together(const Together&) = delete;
		Together& operator=(const Together&) = delete;
		void done();

	private:
		Library& library_;
		int depth_;                    // the library's depth before this one began
		bool done_ = false;
	};
	// Brings what was written lately into the library file itself (it waits in a file beside it
	// until then). Done by itself now and then and when the library is closed properly; worth
	// asking for after a lot was written.
	void tidy();
	// While one of these is there, the library takes in a great deal at once (a scan): more of the
	// file is kept in memory (64 MiB instead of 2), and the log beside it is brought into it less
	// often (each time waits for the disk). Nothing else changes: every change is kept as before.
	class Bulk {
	public:
		explicit Bulk(Library& library);
		~Bulk();
		Bulk(const Bulk&) = delete;
		Bulk& operator=(const Bulk&) = delete;

	private:
		Library& library_;
	};
	// How long a change waits for another connection's to end before it fails with "database is
	// locked": five seconds unless set (tests set less).
	void wait_at_most(int ms) { db_.wait_at_most(ms); }

	// --- Questions -------------------------------------------------------------------------------
	std::vector<AlbumRow> albums(const AlbumQuery& query = {});
	bool album(int64_t id, AlbumRow& out);
	// In playing order. With `alternates`, the other forms of the tracks are listed too.
	std::vector<TrackRow> album_tracks(int64_t album, bool alternates = false);
	bool track(int64_t id, TrackRow& out);
	// The tracks of many albums in one question (of every album, if none is named): each
	// album's in its playing order, without the other forms of a disc; the albums in the order
	// of their numbers, so the asker puts them in the order it shows them in.
	std::vector<TrackRow> tracks_of_albums(const std::vector<int64_t>& albums = {});
	// Many tracks by their numbers, in a few questions (a queue of last time being taken up
	// may be a whole library; asked one by one, a hundred thousand took three seconds). In no
	// order; a number that is no track's is left out.
	std::vector<TrackRow> tracks(const std::vector<int64_t>& ids);
	// The track a file (or a track of a disc image) is in the library, or 0.
	int64_t find_track(const TrackRef& ref);
	// Every track the library knows in a file (by its full path) that is there: the tracks of a
	// disc image in both its forms, of an album in one file, or the one track. None: not known.
	std::vector<TrackRow> file_tracks(const std::string& path);
	// Whether the file is one of the library's own (under one of its folders, read or not, there
	// now or away): what nothing of Arietta may write over.
	bool holds_file(const std::string& path);
	// Every track that is there, as the player is handed it, with its file's signature (empty: none), one after
	// the other and in no order.
	void each_track(const std::function<void(const TrackRef&, const std::string& signature)>& said);
	std::vector<PersonRow> people(Role role = Role::AlbumArtist);
	// The composers of classical music: those with a track that names its work (WORK) or is of a
	// classical genre (classical_genre_key), counted with all their tracks. A library's composers
	// are mostly the writers of songs, hundreds of them, among whom the classical ones are lost.
	std::vector<PersonRow> classical_composers();
	std::vector<GenreRow> genres();
	// A track's composers and its genres, each as one text with "; " between several.
	std::pair<std::string, std::string> composers_and_genres(int64_t track);
	// The kinds of file there are tracks of ("FLAC", "DSF"), with how many, the most first; and the
	// decades of the albums (1970, 1980), for the choices above the lists.
	std::vector<std::pair<std::string, int>> formats();
	std::vector<int> decades();
	// Tracks a person is credited on in a role, by album and playing order.
	std::vector<TrackRow> person_tracks(int64_t person, Role role);
	// What somebody is called ("": nobody the library knows), and whether a track that is there
	// credits them in this role.
	std::string person_name(int64_t person);
	bool credited(int64_t person, Role role);
	// A composer's works (the tags' WORK), each with its recordings. Works are told apart by their
	// folded names and are in the order of those, figures read as numbers ("No. 9" before
	// "No. 10"); recordings by year, then album; a recording's tracks in the order of their
	// movements where every one has a number, else in the album's. The pieces that name no work
	// come last, one recording per album.
	std::vector<WorkRow> works_of(int64_t composer);
	// Words in any order, each the beginning of a word in a title, a name, an album: "dav bow her".
	SearchResult search(const std::string& text, int limit = 50);
	FolderListing folder(int64_t root, const std::string& folder_in_root);
	// Every track in a folder and in the folders below it, folder by folder in order of file names.
	std::vector<TrackRow> tracks_under(int64_t root, const std::string& folder_in_root);
	LibrarySummary summary();
	bool any_tracks();                 // whether there is anything at all (summary() counts, which takes longer)
	// Files that are there but could not be read, with the reason.
	std::vector<std::pair<std::string, std::string>> unreadable_files();
	// Files the scans did not find any more, the longest gone first (at most `most`): forgotten with
	// their tracks after a time (finish_changes) unless they are found again.
	struct GoneFile {
		std::string path;                                 // where it was
		int64_t since = 0;                                // seconds since 1970
		int64_t tracks = 0;
	};
	std::vector<GoneFile> gone_files(size_t most = 500);
	// Albums with no picture in their files, beside them or kept from a lookup (id, title and artist
	// filled in), by artist and title (at most `most`).
	std::vector<AlbumRow> albums_without_picture(size_t most = 500);

	// --- What the listener does ------------------------------------------------------------------
	void set_rating(int64_t track, int rating);           // 0 to 10; 0 takes the rating away
	void count_play(int64_t track);
	void count_skip(int64_t track);
	// Where a long track was left, for it to go on from there when the listener starts it by
	// itself again (`going_on_from`). Noted whenever it stops being heard; 0: from its beginning.
	void note_left(int64_t track, double left_at, double duration, bool ended);
	double left_off(int64_t track);
	// The long tracks left in the middle that are there, the latest left first, with where each
	// was left (the home page's "Go on").
	std::vector<std::pair<TrackRow, double>> left_off_tracks(int limit);
	// The albums whose tracks were played last, the latest first.
	std::vector<AlbumRow> albums_played_lately(int limit);
	// What another player knows (read by read_player in player_import.h), matched to the library's
	// tracks by path: the same path, the same with capitals aside, or the only file of the library
	// whose last two or three parts of the path are the same (so a record from another computer,
	// or MPD's paths inside its own folder, still fit). Ratings go to tracks that have none; plays
	// and skips are added, and noted per player, so that taking in the same record again adds only
	// what was played there since; the last play is the later of the two; playlists are made where
	// no playlist has their name. Nothing is changed unless `write` (the report says what would be).
	// imports.cpp.
	ImportReport import_player(const PlayerRecord& record, bool write);
	// Marks every file that has not been read since ratings in files are read, to be read at the
	// next scan (a library from before that has them only for files that changed since). The
	// number of files marked.
	int read_ratings_again();
	int ratings_unread();                                 // the files that would mark

	// --- What was listened to (listening.cpp) -----------------------------------------------------
	// A record of what was heard and for how long, so that the library can say what was
	// listened to: this week, this year, most of all. One row for each time something stopped
	// being heard after at least `kShortestListen` seconds of it (or enough of it to count as
	// a play). A row names its track, and also notes what the track was called: so it still
	// says something when the track has left the library, and music from outside the library
	// (track 0) has its place in it too. For a track that is there, its names of today count.
	struct Listen {
		int64_t at = 0;                // when it ended, in seconds since 1970; 0: now
		int64_t track = 0;             // the library's track; 0: music from elsewhere
		double seconds = 0;            // how long it was heard
		bool counted = false;          // a play: to its end, half of it, or four minutes
		// Music from elsewhere: what it was. For a track of the library these are the library's.
		std::string title, artist, album;
		double length = 0;
		std::string format;            // the kind of file: "FLAC", "DSF" ...
		bool dsd = false, lossless = false;
	};
	static constexpr double kShortestListen = 5;
	// False if it was too short to keep.
	bool add_listen(const Listen& listen);

	struct ListeningTotals {
		double seconds = 0;            // heard in all
		int listens = 0, plays = 0;    // rows, and those of them that count as plays
		int tracks = 0, albums = 0, artists = 0;      // different ones
		int days = 0;                  // days on which something was heard
		double dsd_seconds = 0, lossless_seconds = 0, lossy_seconds = 0;      // DSD; PCM without loss; the rest
		int64_t first = 0, last = 0;   // the first and the last listen in that time; 0: none
	};
	// Of everything that ended from `from` up to but not at `to` (seconds since 1970; to 0: no end).
	ListeningTotals listening_totals(int64_t from = 0, int64_t to = 0);

	// One line of a list of what was heard most.
	struct Listened {
		std::string name;              // the artist, the album, the track, the genre
		std::string by;                // of an album or a track: who it is by
		int64_t id = 0;                // the person, album, track or genre in the library; 0: not there (any more)
		int plays = 0;
		double seconds = 0;
	};
	// Artists, albums and genres by the time they were heard, tracks by how often they were
	// played. A track by two artists counts for each; genres are those of tracks that are there.
	enum class Most { Artists, Albums, Tracks, Genres };
	std::vector<Listened> most_listened(Most what, int64_t from, int64_t to, int limit);

	// How the listening is spread, by the listener's clock as it stood when each thing was
	// heard (a row notes how far that was from the time it is kept in: music heard at nine in
	// the evening stays music of nine in the evening, wherever the listener is now): over the
	// days or months from the first to the last of the time asked about (every one of them,
	// also those without music; "2026-11-29", "2026-11"), over the hours of the day ("00" to
	// "23"), or over the days of the week ("1" Monday to "7" Sunday).
	enum class Spread { Days, Months, Hours, Weekdays };
	struct Slice {
		std::string label;
		double seconds = 0;
	};
	std::vector<Slice> listening_spread(Spread by, int64_t from, int64_t to);

	struct ListenRow {
		int64_t id = 0, at = 0, track = 0, album_id = 0;
		double seconds = 0;
		bool counted = false;
		bool there = false;            // its track is in the library and its file is there
		std::string title, artist, album;
	};
	// The latest first.
	std::vector<ListenRow> listens(int limit);
	// Forgets what ended before a time, or everything (0). The counts of plays stay.
	void forget_listens(int64_t before = 0);
	// When the first thing in the record was heard; 0: the record is empty.
	int64_t listening_since();
	// How many of the library's tracks have been played at least once, and how many there are.
	std::pair<int, int> played_of_all();

	// --- Corrections -----------------------------------------------------------------------------
	// What the listener says a track is, where its file says otherwise or nothing. Kept here and
	// not written into the file: so it works for a track of a disc image as for any other, and
	// no file is ever touched. The fields: title, artist, album, albumartist, composer, genre,
	// date, track, disc. Several artists, composers or genres are divided by ";". An empty
	// value says "none", over whatever the file says.
	//
	// A correction goes over what the file says each time the file is read (write_track), and
	// the file is marked to be read at the next scan: **run a scan after correcting**
	// (scanner.h), and the track, its album, the artists and the words to search by all follow,
	// by the one way everything gets into the library. Corrections belong to the track as its
	// rating does: they stay when the file is tagged anew, renamed or moved.
	static bool can_correct(std::string_view field);
	// False if the field is none of the above or the track is not there.
	bool correct(int64_t track, const std::string& field, const std::string& value);
	// Back to what the file says: one field, or all of them. `written`: the file says it itself now
	// (names_job.h), so the lists go on showing names as the listener wrote them.
	void uncorrect(int64_t track, const std::string& field = {}, bool written = false);
	// The file says this name itself now: the correction goes, unless the listener has put it otherwise since
	// the name was read to be written. The file is read again by the next scan either way.
	void file_says_name(int64_t track, const std::string& field, const std::string& value);
	std::vector<std::pair<std::string, std::string>> corrections(int64_t track);
	// The same for every track of an album, both forms of a disc that has two.
	bool correct_album(int64_t album, const std::string& field, const std::string& value);
	void uncorrect_album(int64_t album, const std::string& field = {});
	// How many tracks of the album have a correction.
	int corrected_in_album(int64_t album);
	// The picture the listener chose for an album (an image file of Arietta's own keeping,
	// say one looked up for an album that has none): it counts before whatever the album's
	// files and folders have. Kept with the album's tracks like a correction, so it stays
	// with them when the album is called something else, and goes with "back to what the
	// files say". Empty: none chosen (any more). Like a correction it is seen after a scan.
	bool set_album_picture(int64_t album, const std::string& image_path);
	std::string album_picture(int64_t album);
	// What of the corrections could be written into the files themselves (tag_writer.h,
	// names_job.h), file by file: the file, its tracks that have corrections, and the names.
	// A disc image, or a file that holds several tracks, cannot take them, and `why_not` says
	// so: their names stay here. `album` 0: of every album; `track` not 0: of that track only.
	struct NamesWork {
		std::string path;
		std::vector<int64_t> tracks;
		std::vector<std::pair<std::string, std::string>> names;       // field and value
		std::string why_not;
		std::string left;              // the names that were put right for another recording that lay there before: why they are not among these
		// The file as it was read, by which it is known for the same recording before it is written into.
		int64_t file = 0, size = 0, mtime = 0;
		std::string signature;
	};
	std::vector<NamesWork> names_work(int64_t album = 0, int64_t track = 0);
	// The same for the library's ratings: each track whose rating is not what its file said at
	// the last reading (or was not read for it since, if it has a rating here), as the field
	// "rating" with 0 to 10.
	std::vector<NamesWork> ratings_work(int64_t album = 0, int64_t track = 0);
	// A file was written by Arietta (names_job.h): what it is known by from now on. The next scan reads it.
	void file_written(int64_t file, int64_t size, int64_t mtime, const std::string& signature);
	// What a file says of a track's rating, now that it was written there.
	void file_says_rating(int64_t track, int rating);
	// The same for loudness: the files of tracks Arietta has measured (and their album as a
	// whole, where they belong to one), whose tags do not say what was measured, as ReplayGain
	// says it: "track_gain" and "album_gain" in dB against -18 LUFS (the reference, whatever
	// the listener's own target), "track_peak" and "album_peak" as a fraction of full scale,
	// plain numbers. No album fields for a track of no album. Not DSD: other players make PCM
	// of it at levels of their own, so a gain measured here would not fit what they play.
	std::vector<NamesWork> loudness_tags_work(int64_t album = 0, int64_t track = 0);
	// What a file says of a track's loudness, now that it was written there (a field as above).
	void file_says_loudness(int64_t track, const std::string& field, double value);
	// A track's genres as the library has them, in their order; and who is credited on it in a role.
	int64_t size_of(const std::string& path);              // of a file as it was when it was last looked at; 0: not known
	std::string signature_of(int64_t track);
	std::vector<std::string> genres_of(int64_t track);
	std::vector<std::string> people_of(int64_t track, Role role);

	// --- Loudness ---------------------------------------------------------------------------------
	// Arietta measures how loud tracks and albums are (engine/loudness.h; loudness_job.h does the
	// work) and keeps the numbers here, where they do not touch the files. They count before what
	// the files' tags say.
	struct LoudnessJob {
		int64_t album = 0;                                // 0: a track that belongs to no album
		std::vector<TrackRow> tracks;                     // to be measured together: one form of one album
	};
	// What is to be measured: albums of which a track has no measurement that still fits it, or
	// which have gained or lost a track since. With `again`, everything.
	std::vector<LoudnessJob> loudness_work(bool again = false);
	struct TrackLoudness {
		int64_t track = 0;
		double lufs = 0, peak = 0;                        // lufs of -200: silence, nothing to measure
		bool measured = true;                             // false: it could not be measured (its own
		                                                  // loudness stays unknown, its album's is kept)
		double seconds = -1;                              // the length of what was measured (-1: as the library has it)
	};
	// The tracks of one job, with the loudness and the highest sample of them taken together. A track
	// whose file became other music meanwhile (another length) is left to be measured still.
	// `album_tracks`: how many tracks the album has (-1: as many as are given); fewer given than it
	// has leaves the album to be measured still.
	void store_loudness(const std::vector<TrackLoudness>& tracks, double album_lufs, double album_peak, int album_tracks = -1);
	struct LoudnessCount {
		int64_t tracks = 0, measured = 0, from_tags = 0;  // from_tags: not measured, but the file says
	};
	LoudnessCount loudness_count();

	// --- Playlists --------------------------------------------------------------------------------
	// They live in the library and not in files of their own, because an entry is a track of the
	// library: it stays the same entry when the file is tagged anew, renamed or moved, and it can
	// be one track of a disc image. playlist_file.h reads and writes them as M3U files.
	int64_t add_playlist(const std::string& name);         // a name that is taken gets a number: "Mix", "Mix 2"
	// A playlist that keeps itself by a rule. 0, and why in `error`, if the text is not a rule.
	int64_t add_smart_playlist(const std::string& name, const std::string& rule, QueryError* error = nullptr);
	// Another rule for it. False if the text is not a rule, or the playlist is not one of that kind.
	bool set_playlist_rule(int64_t id, const std::string& rule, QueryError* error = nullptr);
	// A rule read with the library's playlists at hand ("in NAME", query.h). `playlist`: the one
	// whose rule it is, if it is one (a rule cannot ask for what is in its own playlist).
	bool parse_rule(std::string_view rule, TrackQuery& out, QueryError* error = nullptr, int64_t playlist = 0);
	// What a rule finds, as of now. False if the text is not a rule.
	bool find_by_rule(const std::string& rule, std::vector<TrackRow>& out, QueryError* error = nullptr, int64_t playlist = 0);
	std::vector<TrackRow> tracks_where(const TrackQuery& query);
	// How many that is and how long, without reading the tracks themselves.
	void totals_where(const TrackQuery& query, int& entries, double& seconds);
	// Not one found in a folder (its name is the file's), nor to a name another of the listener's own has: false then.
	bool rename_playlist(int64_t id, const std::string& name);
	void remove_playlist(int64_t id);                              // the same: it goes when its file goes
	// `totals` false: how much is in those that keep themselves is left out (0): each asks its rule.
	std::vector<PlaylistRow> playlists(bool totals = true);                  // the listener's own by name, then those found in the folders by name
	bool playlist(int64_t id, PlaylistRow& out);
	// Capitals and accents aside; the listener's own before one found in a folder (`own_only`: only
	// those); 0: there is none. Where nobody has the name as it is written, `nearest` is the one that differs from
	// it in signs alone ("C#" for "C?"): to look at, never to change or remove.
	int64_t find_playlist(const std::string& name, bool own_only = false, int64_t* nearest = nullptr);
	// A copy as one of the listener's own, to change: the entries it holds now (one that keeps
	// itself: what its rule finds now). 0 if there is no such playlist.
	int64_t copy_playlist(int64_t id, const std::string& name);
	std::vector<PlaylistEntry> playlist_entries(int64_t id);
	// `at`: before the entry at that place; -1 or past the end: at the end.
	void add_to_playlist(int64_t id, const std::vector<PlaylistAddition>& what, int at = -1);
	// Which of `what` are in the playlist already (the same track of the library, or for music
	// the library does not hold the same file and part), one answer for each, in order.
	std::vector<bool> in_playlist_already(int64_t id, const std::vector<PlaylistAddition>& what);

	// The listener's own notes (own_notes.cpp): plain text, kept as typed. An empty one takes the
	// note away. A track's note comes with its TrackRow too (`note`).
	std::string track_note(int64_t track);
	void set_track_note(int64_t track, const std::string& text);
	// An album's note is kept with each of its tracks (both forms of a disc), so it follows them
	// when the album is renamed; read back, it is the newest any of them has.
	std::string album_note(int64_t album);
	void set_album_note(int64_t album, const std::string& text);
	void remove_from_playlist(int64_t id, int at, int count = 1);
	void move_in_playlist(int64_t id, int from, int to);
	// Playlists found in the music folders (keep_found_playlists in playlist_file.h does the work).
	struct FoundPlaylist {
		int64_t id = 0;                // 0: a file that was passed over
		int64_t mark = 0;              // the file's size and time when it was read
	};
	std::unordered_map<std::string, FoundPlaylist> found_playlists(int64_t root);    // by the path inside the folder
	// Makes or replaces the playlist of that file, with those entries.
	int64_t keep_found_playlist(int64_t root, const std::string& path, int64_t mark, const std::string& name, const std::vector<PlaylistAddition>& entries);
	// The file is no playlist to show (it is noted, so that it is read again only when it changes).
	void pass_over_list(int64_t root, const std::string& path, int64_t mark);
	// The file is gone.
	void forget_found_list(int64_t root, const std::string& path);

	// --- Stations of internet radio ----------------------------------------------------------------
	// In the order they were kept. An address that is kept already is not kept twice: its row is
	// returned (with the name it had).
	int64_t add_station(const StationRow& station);
	std::vector<StationRow> stations();
	bool station(int64_t id, StationRow& out);
	int64_t find_station(const std::string& url);          // 0: not kept
	void rename_station(int64_t id, const std::string& name);
	void remove_station(int64_t id);
	void move_station(int64_t id, int to);                 // to that place in the order
	void station_heard(const std::string& url);            // listened to once more, now

	// --- What waits to be sent to a service on the network ---------------------------------------
	// (What was listened to, for ListenBrainz, when the listener has asked for that.) Kept until
	// the service has taken it, so that what is listened to while the computer is offline or the
	// service busy goes later, in the order it happened.
	struct Outgoing {
		int64_t id = 0;
		int64_t at = 0;                    // when it happened
		std::string body;
	};
	void post_later(const std::string& service, int64_t at, const std::string& body);
	std::vector<Outgoing> outgoing(const std::string& service, size_t most);   // the oldest first
	void sent(const std::vector<int64_t>& ids);                                // taken: gone from here
	int64_t waiting(const std::string& service);
	// What waits for a service and was put there at or before `until` (all of it by default).
	void forget_outgoing(const std::string& service, int64_t until = INT64_MAX);
	// The catalogue's names for a track (MusicBrainz ids as its tags hold them, "" for none) and
	// its numbers, for what is said about it to a service.
	struct TrackIds {
		std::string recording, release_track, release, release_group, isrc, album_artist;
		int disc = 0, track = 0;
	};
	bool track_ids(int64_t track, TrackIds& out);

	// For tests: the time that is written into the library.
	void set_clock(std::function<int64_t()> clock) { clock_ = std::move(clock); }

private:
	int64_t now() const;
	void make_schema();
	void keep_a_copy(int64_t version);   // `<file>.before-v<version>`, before an upgrade
	void put_names_right();              // a part of the step to version 21 (kUpgrades)
	// `track`: the one that names them so, `corrected`: by the listener's word (see respelt_).
	int64_t person_id(const std::string& name, const std::string& sort_name, int64_t track = 0, bool corrected = false);
	int64_t genre_id(const std::string& name, int64_t track, bool corrected);
	void write_track(int64_t file, int64_t root, const std::string& folder, const std::string& file_name, int64_t track_id, const TrackRecord& record);
	int64_t next_number(const char* kind);                 // for a new row of tracks ("track"), albums ("album") or playlists ("playlist"): never one that was given out before
	void assign_album(int64_t track);
	std::set<std::string> apply_corrections(int64_t track, Tags& tags, int& guessed);   // the fields that have one
	void read_again(int64_t track);
	void count_days();
	std::function<int64_t(int64_t since)> days_away();
	void set_aside(int64_t track);
	void find_by_name(const std::vector<int64_t>& tracks, const std::string& file_name);   // the words that hold their file's name
	// Files with tracks that `which` (SQL over t) finds, for names_work and ratings_work.
	std::vector<NamesWork> files_work(const char* which, int64_t album, int64_t track, const std::function<void(int64_t, NamesWork&)>& add);
	void refresh_album(int64_t album);
	std::string album_title(int64_t album);
	// `enough_seconds`: stop reading once the tracks read are longer than that together (0: read all).
	std::vector<TrackRow> track_rows(Statement& statement, double enough_seconds = 0);
	void count_smart(PlaylistRow& p, bool totals);
	void relink_playlists();
	int64_t zone_at(int64_t when);                        // how far the listener's clock is ahead of `when`, in seconds
	bool keeps_itself(int64_t playlist);
	bool changed_by_hand(int64_t playlist);               // neither one that keeps itself nor one found in a folder
	void put_into_playlist(int64_t id, const std::vector<PlaylistAddition>& what, int at);
	Statement rule_statement(const TrackQuery& query, const std::string& select, bool ordered);
	void playlist_changed(int64_t id);

	Db db_;
	int depth_ = 0;                                       // begin() inside begin()
	bool spoilt_ = false;                                 // a part of the change in progress failed
	void undo(int to);                                    // back to depth `to` (see library.cpp)
	std::unordered_set<int64_t> touched_albums_;          // by the change in progress; then in albums_due, until finish_changes()
	void keep_touched();
	// People [0] and genres [1] are told apart with capitals and accents aside, and shown in one spelling.
	// Those that files write otherwise than they are shown, with the tracks whose files do, and those
	// a correction names: finish_changes settles which spelling it is to be (settle_spellings).
	struct Spellings {
		std::map<std::string, std::unordered_set<int64_t>> tracks;
		bool due = false;
	};
	std::unordered_map<int64_t, Spellings> respelt_[2];
	void spelt(int kind, int64_t id, const std::string& shown, const std::string& name, int64_t track, bool corrected);
	void settle_spellings();
	// By the folded name: every spelling the listener's corrections have for it, and on which tracks.
	using Said = std::unordered_map<std::string, std::map<std::string, std::vector<int64_t>>>;
	std::array<Said, 2> said_by_listener();
	// The names of corrections that were taken back or replaced in the change in progress, folded: how files
	// write them where that is kept, and how the corrections did. Settled when the change is done (commit).
	struct TakenBack {
		std::string before;
		std::set<std::string> said;
	};
	std::map<std::string, TakenBack> taken_back_[2];
	void settle_spelling(int kind, int64_t id, const std::string& shown, const std::string& key, const Said& said, const TakenBack& gone, const Spellings* met);
	std::string spelt_by_texts(int64_t person, const std::string& key, const std::string& current);
	void take_back(int64_t track, const std::string& field, const std::string& value, bool written);
	void settle_taken_back();
	// The words to find tracks by, by track: written together at the end of a change (commit). Put
	// in with each track, they made SQLite write its search index out and merge it for every one: it
	// does so at the next statement that can fail part way, which giving the track its album is.
	std::map<int64_t, std::array<std::string, 6>> words_due_;
	int64_t scan_ = 0;                                    // the scan that stores now, 0 for none
	std::map<int64_t, std::string> more_due_;             // the last of the six alone: a file that has another name now
	void write_words();
	bool relink_due_ = true;                              // a track came or came back since playlists were relinked
	std::function<int64_t()> clock_;
};

// The folder that stands for an album: the file's folder without what only says which disc of a
// set it is ("Album/CD2", "Album/Disc 1 of 2", "Album/CD2 - Sessions" and "Album (Disc 2)" give "Album").
std::string album_folder(const std::string& folder_in_root);
// "Album (Disc 2)" gives "Album" and 2, "Album [CD1 - Early Years]" also the disc's own name; a
// title without such an ending comes back as it is, with 0.
std::string without_disc_suffix(const std::string& album_title, int& disc, std::string* disc_subtitle = nullptr);
// "Various", "VA", "Razni izvođači": a name that stands for no artist in particular.
bool means_various_artists(const std::string& name);
// "FLAC 24/96", "DSD64", "MP3 320k".
std::string format_label(const std::string& format, int rate, int bits, int kbps, bool lossless);

}  // namespace arietta
