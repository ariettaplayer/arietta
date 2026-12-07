// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What an SACD image says about its music, as it is written on the disc: no area or track number
// worked into the titles, text in UTF-8 whatever the disc's character set, padding and stray
// spaces removed, the date with month and day where the disc gives them.
#include <string>
#include <vector>

#include "engine/source.h"

class sacd_disc_t;

namespace arietta {

struct SacdTrackText {
	std::string title, performer, composer, songwriter, arranger, message;
	std::string isrc;                  // the recording's international code, 12 characters, if given
	std::string genre;
	double seconds = 0;                // up to the start of the next track, as it is played
};

struct SacdAreaText {
	TrackRef::Area area = TrackRef::Area::Stereo;
	unsigned channels = 0;
	bool dst = false;                  // stored DST-compressed
	std::vector<SacdTrackText> tracks;
};

struct SacdDiscText {
	// An album can be a set of discs; each disc then has texts of its own beside the album's.
	std::string album, album_artist, album_publisher, album_copyright, album_catalog_number;
	std::string disc_title, disc_artist, disc_publisher, disc_copyright, disc_catalog_number;
	unsigned disc_number = 0, disc_total = 0;   // 0: the disc does not say it is part of a set
	std::string date;                  // "2003", "2003-05" or "2003-05-12"
	std::string genre;
	bool swapped_back = false;         // the disc had title and artist the wrong way round (see sacd_text.cpp)
	std::vector<SacdAreaText> areas;   // the stereo area first

	// For display: the album's text, or the disc's where the album has none.
	const std::string& title() const { return !album.empty() ? album : disc_title; }
	const std::string& artist() const { return !album_artist.empty() ? album_artist : disc_artist; }
	const SacdAreaText* find(TrackRef::Area area) const;
};

// Reads the texts of an image file. False if it is not a readable SACD image.
bool read_sacd_text(const std::string& path, SacdDiscText& out, std::string* error = nullptr);

// The same from a disc that is open already. Without `durations` the reader's state is left alone.
SacdDiscText sacd_text_of(sacd_disc_t& disc, bool durations);

// One text as the readers return it, made clean: valid UTF-8, no control characters, runs of
// spaces as one, none at the ends.
std::string clean_disc_text(const std::string& raw);

}  // namespace arietta
