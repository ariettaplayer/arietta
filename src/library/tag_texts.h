// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The texts in a file's tags as the bytes of the file say them, read by our own code and not by the
// library that writes tags (TagLib). That library gives an empty text for one it cannot read (a WAV
// file's list in Windows' letters, a comment that says it is UTF-8 and is not), passes over a second
// tag of a kind, and writes the tag back without what it did not read. A check that reads the file
// and its copy with the same library sees nothing missing; this one does (tag_writer.cpp).
//
// Read are: the INFO lists of WAV files, ID3v2 tags wherever they lie (at the front, in a chunk of
// WAV, AIFF and DSDIFF, where a DSF file points), Vorbis comments (Ogg, FLAC), APE tags at the end
// of a file, and every one of MP4's atoms, whatever kind it says its value is (one that is no text by what
// it says: a number in figures, the track as "3/12", anything else its bytes). Not WMA's, whose letters every
// program reads alike.
#include <string>
#include <vector>

namespace arietta {

struct TagText {
	std::string tag;               // which tag it is in: "INFO", "ID3v2", "comments", "APE", "MP4"
	// What it is called there: "IART", "TPE1", "TXXX:OWN NAME", "ARTIST", "\xA9nam". In capitals where
	// capitals mean nothing (comments, APE, a tagger's own names), an ID3v2.2 frame by its later name.
	std::string name;
	std::string text;              // in UTF-8; where the bytes are no text of the kind they say, the bytes
	bool readable = true;          // false: they are not
};

// One entry for each value that is not empty. False, and why, where the tags do not lie as they
// should or are too large to be looked at; `out` then has what was read before.
bool read_tag_texts(const std::string& path, std::vector<TagText>& out, std::string* problem = nullptr);

}  // namespace arietta
