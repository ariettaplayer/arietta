// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The folder the converter writes into, and all that a job does to it (convert.h says what a job is).
//
// The folder is not Arietta's: a card, a phone's folder, a music folder. Others put files into it, change
// what is there, take it away in the middle; the disk fills up, the program is ended. So:
//
// - One job at a time has the folder: `.arietta-converting` is locked for as long as it works, and gone after it.
// - What was made is known by all of its bytes (Made::sum, in the folder's record). Whatever is not that is
//   somebody's, also what an Arietta before 1.0.0 made, which noted no sums.
// - **Moved first, then looked at, then decided.** Whatever is to give way gets a hidden name beside its own, and
//   only there is it looked at: nobody puts another in its place between the look and what follows from it. If it
//   is not what the record says, it goes back to its name (or, where that is taken by now, to the name with a number
//   behind it), and nothing takes its place. The new file is looked at in its place in the same way.
// - Nothing is ever removed or written over under the name it is seen by, and a file goes only when what comes
//   for it is in its place.
// - What is about to be done is written down before, in the file that is locked: a job that is broken off, however,
//   is undone by the next one, or finished where all of it was there. The same lines are the record of what this
//   job made until the record itself is written, at the end; if that fails they stay, and the next job goes on by them.
//
// What it does not see: a program that still has a file open and writes into it after it was looked at.
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/file_swap.h"

namespace arietta {

// Which music a file was made from, whatever its names and choices: the library's track ("7@1700000000",
// its number and when it was added), its place on the disk, the music itself (its signature). Any of
// them alike is the same track: one renamed in the library, one replaced by a better file at its
// place, a library made anew. None of them: another edition with the same names, say.
//
// That does not say that it is the same recording. Where a file is gone, a scan gives its number to
// another it takes for the same one moved (the same names and length), be it another rip or the very file
// that was made from it; and at its place there may be another file by now. (Some kinds of file have another
// signature once their tags are changed; that counts as another recording as well, for want of knowing.)
struct Origin {
	std::string track, place, music;   // empty: not known
	bool known() const { return !track.empty() || !place.empty() || !music.empty(); }
	bool same(const Origin& o) const { return (!track.empty() && track == o.track) || (!place.empty() && place == o.place) || (!music.empty() && music == o.music); }
	bool same_recording(const Origin& o) const { return music.empty() || o.music.empty() ? !place.empty() && place == o.place : music == o.music; }
};

// A file the converter made in the folder, as the folder's record has it.
struct Made {
	std::string key;                   // what it was made from, and how
	uint64_t size = 0;
	std::string sum;                   // of all its bytes (sum_of); empty: an Arietta before 1.0.0 made it, or it is somebody else's by now
	std::set<std::string> owners;
	Origin origin;                     // unknown for what an Arietta before 0.6.4 made
	bool proven() const { return !sum.empty(); }
	void not_ours();
};
using Record = std::map<std::string, Made>;     // by the file's path inside the folder

inline constexpr const char* kKept = "*";                 // Step::was: "01 Title.flac" becomes "01 Title (2).flac"
inline constexpr const char* kPlaylistKey = "playlist";   // the key of a playlist the converter wrote

// Whether a path inside the folder stays in it, with every link on the way followed: as far as there is a way
// already, since folders that are not there yet are made.
bool stays_inside(const std::string& folder, const std::string& rel);
bool is_a_file(const std::string& path);           // and no link to one
// "Folder/01 Title (2).flac" as "Folder/01 Title.flac" and 2; 1 for a name without a number. And the other way.
std::pair<std::string, int> without_number(const std::string& rel);
std::string with_number(const std::string& rel, int n);

class ConvertFolder {
public:
	explicit ConvertFolder(std::string folder) : folder_(std::move(folder)) {}

	// What was made in it, for a plan: nothing is touched. False, and why, where nothing may be done in it.
	bool look(std::string& refused);
	// For a job: nobody else's until close(), and what a job before left unfinished is put right.
	bool open(std::string& refused);
	Record record;

	std::string at(const std::string& rel) const;
	// Whether what lies there is what was made, to the last byte.
	bool as_made(const std::string& rel, const Made& made) const;
	// What tells a file from what may lie in its place later, where the listener said that it may go whatever it is:
	// its length, its time and a look at some places of it, since reading all of a full card takes hours.
	static std::string seen(const std::string& path);

	// The names under which files are about to be made: what is left of them if the job is broken off goes.
	bool names_work(const std::vector<std::string>& works, std::string& why);

	struct Step {
		std::string rel;
		std::string work;              // the new file, whole and on the disk, beside its place under a hidden name
		Made made;                     // what the record is to say of it: its size and sum, above all
		std::string was;               // what may be there and give way: a sum, or what seen() said; empty: nothing may;
		                               // kKept: any file, which is kept beside the new one
	};
	struct Answer {
		enum Kind {
			Done,
			Taken,                     // something is there where nothing was
			Changed,                   // what is there is not what may give way
			Failed
		} kind = Done;
		size_t which = 0;              // the step that did not go
		std::string why;
	};
	// These files get their places, all of them or none, and what was there goes.
	Answer put(const std::vector<Step>& steps);
	// A small file of this text, made for put().
	bool write(const std::string& text, Step& step, std::string& why);
	// Files the converter made go, each by itself, with the folders that leaves empty. Which are gone (and out of
	// the record; what turned out to be another file is marked as that there).
	std::vector<bool> take_away(const std::vector<std::string>& rels);
	// A new file under its hidden name is not wanted: gone, if it is the one (by its sum, where that is known).
	static bool let_go(const std::string& work, const std::string& sum);
	// The same here; what cannot go now does when the folder is next written into.
	void discard(const std::string& work, const std::string& sum) { unfinished_ = !let_go(work, sum) || unfinished_; }

	// The record is written, and the folder is anybody's again.
	bool close(std::string& error);
	std::vector<std::string> notes;        // what the listener should know
	std::set<std::string> spoken_for;      // names (without capitals: fold) that the job has other plans for: no file gets one with a number

private:
	struct Move {
		std::string rel, work, aside, was;
		Made made;
	};
	struct Group {
		std::vector<Move> moves;
		enum State { Open, Done, Undone } state = Open;
	};
	bool read_record(std::string& refused);
	static bool read_notes(const std::string& text, std::vector<Group>& groups, std::vector<std::string>& works, size_t& good);
	bool note(const std::string& text, bool flush, std::string& why);
	bool begin(std::vector<Move>& moves, std::string& why);
	bool to_aside(Move& m, Answer& a);
	bool to_place(Move& m, Answer& a);
	bool back(const std::string& aside, const std::string& rel, const std::string& was, bool beside = false);
	bool undo(const std::vector<Move>& moves, bool earlier_job);
	void finish(const std::vector<Move>& moves);
	void now_made(const std::vector<Move>& moves);
	void remove_empty_folders(const std::string& rel);
	void flush_folders();

	std::string folder_;
	std::unique_ptr<LockedFile> lock_;
	uint64_t noted_ = 0;                   // how long the notes are
	std::string record_text_, record_sum_;     // the record as it was read
	std::set<std::string> changed_;        // folders in which files got their places, and that may not be on the disk yet
	std::string stuck_;                    // why nothing more is done: something could not be put back
	bool unfinished_ = false;              // something is left for the next job
};

}  // namespace arietta
