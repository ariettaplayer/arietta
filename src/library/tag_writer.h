// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Names written into a file's own tags: what the listener put right in the library
// (Library::correct) made part of the file, so that every other program sees it too.
//
// A music file is the one thing here that cannot be made again, so nothing is ever written
// into one. The names are written into a copy beside it, and the copy takes the file's place
// only when all of this has been found true of it:
// - read back with the library's own reader, it says the names that were asked for;
// - every other tag is as it was, value for value, and so is every picture and whatever else
//   of the kind the file carries;
// - every text its tags hold by our own reading of the file's bytes (tag_texts.h) is in the copy
//   too: the library that writes tags leaves out what it cannot read, and does not say so;
// - decoded from its first sample to its last, it gives the audio the file gives, bit for bit;
// - the file itself has not changed in the meantime.
// If anything is not so, the copy is thrown away, the file is as it was, and the reason is
// said. Then the name stays where it was: in the library.
//
// What is written is the names and nothing else; in particular nothing is "tidied":
// - tags that were not asked about are not written anew. In an ID3v2 tag only the frames of
//   the names are taken out and put in; a FLAC file's comments are written by our own code
//   (flac_tags.h), every other entry to the letter and in its place. The other kinds of tag
//   go through TagLib's list of names and values, which is what they are (in Ogg files it
//   writes the names of all comments in capitals and in the order of the alphabet, which
//   means nothing to a reader);
// - a tag keeps its kind and version (an ID3v2.3 tag is written as ID3v2.3; a file without
//   tags gets the kind its format has by custom, MP3 and DSD files ID3v2.3);
// - older tags a file carries beside its main one (ID3v1, the INFO list of a WAV file) get
//   the names too, as far as they have room for them, and none is added or removed (an ID3v1
//   tag's other bytes stay to the letter: the last two of its comment, which a newer form of it
//   has the track's number in, too);
// - several artists or genres are written the way the file writes several already; else as
//   one value each where the kind of tag has that custom (Vorbis comments, APE tags,
//   ID3v2.4), and as one value with "; " between the names elsewhere, which every program
//   shows as it is;
// - "3/12" stays "of 12" when the number changes;
// - a name to sort by that belonged to the old name goes with it.
//
// A rating (the field "rating", 0 to 10) goes where other programs look for one: an ID3v2
// tag's POPM frames (each in its owner's scale, owner and counter kept; one without an owner
// where there is none), the FMPS_RATING, RATING and RATING:<who> a file has in their own form,
// and FMPS_RATING in Vorbis comments and APE tags that have none; in MP4 Strawberry's
// "----:com.apple.iTunes:FMPS_Rating" and Kid3's "rate" where they are (the first where neither
// is), in WMA "WM/SharedUserRating" (whole stars) and "FMPS/Rating" where they are (the first
// where neither is).
//
// MP4 is written atom by atom, each under the name the file has for it, and checked atom by atom.
//
// Not written to: disc images, files that hold several tracks (their names are a cue sheet's
// or the image's own), files that are protected against writing or have a second name on the
// disk (a hard link: the other name would keep the old file).
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/file_swap.h"

namespace arietta {

// One name to write: the field as corrections name it (Library::can_correct) and what it is
// to be, several names with ";" between them; nothing: the file is to say nothing about it.
struct NameChange {
	std::string field, value;
};

// A gain or peak in the form taggers write it: "+1.20 dB", "-6.48 dB" (metaflac's form); a peak
// with six figures behind the point; an Opus gain (R128_TRACK_GAIN) as a whole count of 1/256 dB
// against -23 LUFS, from a ReplayGain gain.
std::string gain_text(double db);
std::string peak_text(double peak);
std::string r128_text(double replaygain_db);

// Whether names can be written into a file of this name at all (going by its ending); if
// not, `why_not` says so in words for the listener.
bool takes_names(std::string_view path, std::string* why_not = nullptr);

// Which of these names the file does not say already, by the fields' names. Only reads.
std::vector<std::string> names_missing(const std::string& path, const std::vector<NameChange>& changes, std::string* problem = nullptr);

struct NamesWrite {
	bool ok = false;
	bool same = false;                 // the file says all of it already: there is no copy, and nothing to do
	std::string problem;               // not ok: why, for the listener
	std::string file;                  // the file itself (where the path was a link to it)
	std::string copy;                  // the checked copy that is to take its place
	FileMark seen;                     // the file as it was when the copy was made
	FileMark made;                     // the copy as it was when it had been checked
	std::vector<std::string> written;  // the fields that are different in the copy
	// Where a rating was asked for: what the file says of it now, 0 to 10, which is a star more than
	// the half asked for where the file keeps whole ones only (Traktor's). -1: none was asked for.
	int rating = -1;
};

// The first step, which may run in a helper process (probe.h): the copy, the writing, and
// all the checks. Nothing is changed but the copy's own name coming into being.
// `copy`: the name the copy is to have (working_copy_name of the file itself), for whoever has to clear up
// behind a helper that breaks off; empty: one of its own.
NamesWrite prepare_names(const std::string& path, const std::vector<NameChange>& changes, const std::function<bool()>& cancelled = {}, const std::string& copy = {});
// The second: the copy takes the file's place, unless the file has changed since. The copy
// is gone either way.
bool put_in_place(const NamesWrite& prepared, std::string* problem = nullptr);
// Instead of the second: the copy is thrown away.
void give_up(const NamesWrite& prepared);

// Both steps in this process.
NamesWrite write_names(const std::string& path, const std::vector<NameChange>& changes, const std::function<bool()>& cancelled = {});

// Whether two files hold the same audio: decoded as the player would, every sample of both
// is compared. `problem` says what differs, or why it could not be found out.
bool same_audio(const std::string& one, const std::string& other, std::string* problem = nullptr, const std::function<bool()>& cancelled = {});

}  // namespace arietta
