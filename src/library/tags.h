// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a file says about its music: the tags, read with TagLib and brought into one shape whatever
// the format calls them.
//
// Rules:
// - Several values stay several values. A track by two artists has two entries in `artists`, not
//   one string with a separator in it; the same for composers, genres and the like. A single value
//   with "; " in it is taken apart (the custom where a format has room for one value only). Artists
//   are not split at "/" or "&": AC/DC and Simon & Garfunkel are one artist each. Writers are split
//   at "/" ("Lennon/McCartney") and genres at "," ("Rock, Pop"), as those are commonly written.
// - What ripping programs write for "not known" ("Unknown Artist", "Unknown Album") counts as nothing.
// - What the file writes for display is kept beside the list ("Some Band feat. A Singer").
// - Dates stay as written ("1973", "1973-03-01"); numbers written as "3/12" are taken apart.
// - A tag this struct has no field for is not dropped: it is in `other`, key in upper case.
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace TagLib {
class IOStream;
}

namespace arietta {

struct Tags {
	std::string title, title_sort, subtitle;
	std::vector<std::string> artists;            // who the track is by, one entry each
	std::string artist;                          // as the file writes it for display; empty: the entries joined
	std::string artist_sort;
	std::string album, album_sort;
	std::vector<std::string> album_artists;      // who the album is by; empty: the file does not say
	std::string album_artist, album_artist_sort;
	std::vector<std::string> composers, genres, conductors, lyricists;
	std::vector<std::pair<std::string, std::string>> performers;   // name, and what they play or sing if the file says
	std::string work, movement;                  // classical music: the work a track is part of, and the movement's own name
	int movement_number = 0, movement_total = 0;
	std::string date, original_date;
	int track = 0, track_total = 0, disc = 0, disc_total = 0;
	std::string disc_subtitle;
	bool compilation = false;
	std::string label, catalog_number, comment, lyrics;
	// MusicBrainz identifiers, where a tagger wrote them: they tell tracks and albums apart for certain.
	std::string mb_recording_id, mb_track_id, mb_album_id, mb_release_group_id;
	std::string isrc;                  // the recording's code (ID3's TSRC, ISRC elsewhere)
	// A rating another program wrote into the file, 0 to 10 as the library counts (half stars);
	// 0: none. Read from ID3's POPM frame, FMPS_RATING, RATING (and RATING:<who>) in their
	// common scales, and WMA's WM/SharedUserRating (rating_from_text, rating_from_popm).
	int rating = 0;
	struct Gain {
		bool known = false;
		double db = 0;                           // ReplayGain: what to add so that the loudness is the reference
		double peak = 0;                         // the highest sample, 1.0 = full scale; 0: not given
	};
	Gain track_gain, album_gain;
	std::vector<std::pair<std::string, std::string>> other;

	// The artist line for display.
	std::string artist_text() const;
	std::string album_artist_text() const;
	int year() const;                            // of `date`; 0 if it has none
};

// What the file's header says about the audio, without decoding any of it.
struct FileAudio {
	std::string format;                          // "FLAC", "MP3", "DSF" ...
	double seconds = 0;
	int rate = 0, channels = 0, bits = 0;        // DSD: the rate of the one-bit samples, bits = 1
	int kbps = 0;
	bool lossless = false;
};

struct Picture {
	std::string mime;                            // "image/jpeg"
	std::string kind;                            // "Front Cover", "Back Cover" ... as the file names it
	std::string description;
	std::vector<uint8_t> data;
};

// "A; B": the names one by one, as several are typed into one field (and kept by Library::correct).
std::vector<std::string> names_in(const std::string& value);
// Writers (composers, lyricists) named in one value with commas between them taken apart: only
// where every part is a whole name of two words or more ("Laurence Tolhurst, Robert Smith"), since
// a name is also written surname first ("Moreno, Miguel F.", "Bach, Johann Sebastian"), and a
// band's name may hold a comma ("Crosby, Stills, Nash & Young"). Not for artists.
std::vector<std::string> writers_apart(const std::vector<std::string>& names);

// The scales ratings are written in, as 0 to 10. POPM: 0 to 255 (1, 64, 128, 196, 255 for one to
// five stars, in the ranges Windows Explorer reads them in; 13, 54, 118, 186, 242 as halves,
// which MusicBee is said to write; Traktor's own 51, 102, 153, 204, 255 by its `email`).
// Text: a fraction up to 1 (FMPS), stars up to 5, a scale of ten, or of a hundred.
int rating_from_popm(int value, std::string_view email = {});
int rating_from_text(const std::string& text);
int rating_from_fraction(const std::string& text);    // FMPS's: 0 to 1 whatever it looks like
// And back, as the file is to say it: POPM's value for a rating of 0 to 10.
int popm_from_rating(int rating);

// Reads the tags of a file. False if TagLib does not know the kind of file or cannot read it;
// `error` then says which. `pictures`: the images in the file, if asked for. `has_picture`: only
// whether there is one, which costs nothing.
bool read_tags(const std::string& path, Tags& tags, FileAudio* audio = nullptr, std::vector<Picture>* pictures = nullptr, std::string* error = nullptr,
               bool* has_picture = nullptr);
// The same of a file that is open already, by the ending of its name (one that is still open for writing cannot be opened
// by its name on Windows, but by a program that says it does not mind).
bool read_tags(TagLib::IOStream& stream, Tags& tags, FileAudio* audio = nullptr, std::vector<Picture>* pictures = nullptr, std::string* error = nullptr,
               bool* has_picture = nullptr);

}  // namespace arietta
