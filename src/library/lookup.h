// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Finding an album in a catalogue of the world's records, to take its names and its picture
// from there: the part of it that needs no network.
//
// The catalogue is MusicBrainz (an open one, kept by its users; the cover pictures are in the
// Cover Art Archive beside it). It lists an album as its editions: the first pressing, the
// remaster, the Japanese one with two more tracks. The listener's files are one of those, and
// which one is told best by what cannot be mistyped: how many tracks there are and how long
// each is. So an edition is judged here by title and artist (which is how it was found) and
// then by its tracks against the listener's.
//
// What asks the catalogue, and reads its answers, is the app's (lookup_client.h): nothing is
// asked unless the listener asks, and then the album's title and artist are what is sent.
#include <string>
#include <vector>

namespace arietta {

struct LookupTrack {
	int disc = 1, number = 0;
	std::string title, artist;         // several artists as names with ";" between, as the library takes them
	double seconds = 0;                // 0: not known
};

// An edition of an album as the catalogue lists it.
struct LookupRelease {
	std::string id, group;             // the catalogue's own names for this edition, and for the album whatever the edition
	std::string title, artist;         // the artist as the catalogue writes the line ("Some Band & A Singer")
	std::string artist_names;          // the same as names, ";" between where there are several ("Some Band; A Singer")
	std::string date, first_date;      // of this edition, and of the album's first
	std::string country, label, catalog_number, format, status;
	int tracks = 0, discs = 0;
	bool has_front = false;            // the cover archive has its front picture (known once its details were asked for)
	std::vector<std::string> genres;   // what most agree on first, as the catalogue writes them ("cool jazz")
	std::vector<LookupTrack> tracklist;         // empty until its details were asked for
	int catalogue_score = 0;           // the catalogue's own measure of how well it answers the question, 0 to 100
	// Its discs as the catalogue knows them by their tables of contents (cd_toc.h): the place of
	// each disc in the edition and the names of the pressings of it that were looked at.
	struct Disc {
		int position = 1;
		std::vector<std::string> disc_ids;
	};
	std::vector<Disc> disc_ids;
	int disc = 0;                      // after one_disc(): which of its discs the listener's is (1 for the first); 0: all
	bool exact_disc = false;           // ... and that disc is known by the very table of contents of the listener's
};

// The album as the library has it.
struct LookupAlbum {
	std::string title, artist;
	bool dsd = false;
	std::vector<LookupTrack> tracks;
};

// The question in the catalogue's own language of questions. What the listener's album is
// called is put in quotes there, with the signs that mean something inside quotes written out.
std::string lookup_question(const std::string& title, const std::string& artist);

// How alike two names are, capitals and accents aside: 1 the same, 0 nothing in common.
double names_alike(const std::string& one, const std::string& other);

struct LookupFit {
	int score = 0;                     // 0 to 100
	std::string words;                 // "10 tracks, as yours; lengths within 2 seconds"
	// The same as numbers, for words in another language: the tracks listed and the listener's (0: not
	// known), and the most a length differs by (0: not compared), which is little (`close`) or not.
	int listed = 0, have = 0, seconds = 0;
	bool close = false;
};
LookupFit lookup_fit(const LookupAlbum& mine, const LookupRelease& theirs);

// Which of their tracks each of the listener's is, by its place in `theirs.tracklist`; -1: none.
std::vector<int> lookup_pairs(const LookupAlbum& mine, const LookupRelease& theirs);

// What the edition says the album and its tracks are called, track for track of the listener's.
struct LookupNames {
	std::string title, artist, year;   // the year of the album's first edition, where known
	std::string genre;                 // up to two, "; " between, as names ("Cool Jazz")
	struct Track {
		bool found = false;
		int number = 0;
		std::string title, artist;
	};
	std::vector<Track> tracks;         // one for each of the listener's, in their order
};
LookupNames lookup_names(const LookupAlbum& mine, const LookupRelease& theirs);

// An edition narrowed to the one disc of it that a CD in the drive is: the disc the catalogue
// knows by the CD's own name (`disc_id`, cd_toc.h), else the one with as many tracks of the
// lengths the CD's are. Its tracks are then that disc's alone, numbered on it.
LookupRelease one_disc(const LookupRelease& edition, const std::string& disc_id, const LookupAlbum& mine);

// "cool jazz" as a name: "Cool Jazz". ("r&b" stays "R&B"-like: every word begins with a capital.)
std::string genre_name(const std::string& as_listed);

}  // namespace arietta
