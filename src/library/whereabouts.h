// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where the recordings a library knows are now.
//
// What the listener said of a recording (a rating, plays, notes, corrections, its places in playlists) belongs to the recording and
// not to the path its file had. A scan (scanner.h) finds paths that hold nothing any more, others that hold something else
// than they did, and new ones. Here it is decided which of the recordings known is in which of these files, by rules that are few on
// purpose:
//
// - **Only what is read from a file now is proof of what it holds.** The signature the library keeps of a recording is from the day
//   its file was read; one of the same kind is made of the file that is looked at, whatever kind that is (same_music). What the library
//   knows of a file that looks as it did says where to look, and no more.
// - What is known goes, in this order, each for what is left by the one before, over all files before any is said to go on as it was:
//   1. to the file that holds the same music: at its own path, then at any other, then in a copy that an earlier scan took in;
//   2. to the one that says the same of its music (title, artist, album, length), made anew and put elsewhere;
//   3. at its own path, to what can be the same song, written to or replaced by a better file. Not to one whose music is
//      known from elsewhere, nor while its own is, nor to one that says it is another song.
//      What was gone already goes on only with what has its title or is as long.
// - What could be either of two is neither.
//
// What is found nowhere is gone: kept as missing with all that is known of it, which the listener sees, and as it was when it comes
// back. A rating at another song nobody notices.
//
// Files the listener said nothing of are treated alike; and what one pass here costs is in proportion to the files that changed
// and not to the library.
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "library/library.h"

namespace arietta {

class Whereabouts {
public:
	struct File;
	// A file as the library knows it, whose recording is looked for.
	struct Row {
		int64_t id = 0, size = 0, mtime = 0;           // (the size its signature is of)
		int64_t root = 0;
		std::string path;                              // inside the root: where it was
		std::string print, signature;                  // Library::fingerprint(), file_signature(), when it was read
		int64_t came = 0, added = 0;                   // as Library::KnownFile
		bool again = false, unread = false;            // the same
		bool was_missing = false;                      // before this scan already
		File* here = nullptr;                          // what lies at its path; null: nothing
		bool spoilt = false;                           // what lies there cannot be read, as at the last scan: it stays so, unless found elsewhere

		enum class Is {
			Sought,                                    // not known yet (or not at all: Gone, if nothing is at its path)
			Here,                                      // goes on at its path
			Found,                                     // in another file, `now`
			Copied,                                    // in `into`, a file the library has under another number, which it goes over to
			Gone,                                      // found nowhere; what lies at its path is something else
			Left,                                      // nothing can be said of it: left as it is
		} is = Is::Sought;
		File* now = nullptr;
		int64_t into = 0;
		bool another = false;                          // Here: another recording, as a better file of the same song is
		bool other_album = false;                      // Found, Copied: the recording is of another album there
		bool unsure = false;                           // Gone: a file that may hold it could not be read just now
		bool done = false;                             // the library has it so already

	private:
		friend class Whereabouts;
		double seconds = -1;                           // of its music, where signatures of the fourth kind are to be compared
		int64_t twin = 0;                              // another gone one with the same music, which was found
		bool either = false;                           // several files could be it
		bool elsewhere = false;                        // its music lies in a file that another one with it was found in
	};
	// A file to be looked at: at a path the library does not know, or one that holds something else than it did, or was written to.
	struct File {
		int64_t root = 0;
		std::string path, full;                        // inside the root, and whole
		int64_t size = 0, mtime = 0;
		Row* row = nullptr;                            // what is known to lie at its path
		bool doubtful = false;                         // that its size and time are as they were says nothing
		Row* holds = nullptr;                          // the recording that is in it; null, once all is decided: a new one
		FileRecord record;                             // what was read from it
		std::string print;
		bool known_music = false;                      // of a recording that is known, though nobody can say as which
		// The scanner's own:
		bool answered = false;
		bool was_shut = false;                         // it could not be opened at the last scan either
		size_t* counted = nullptr;
		std::string only_if = {};                      // stored only while its signature is this one still
	};
	struct With {
		std::function<bool()> cancelled;
		std::function<void(const std::string&)> looking_at;       // now and then: a whole path
		// Whether a folder's files may be away and not deleted (by its root's path and the folder in it).
		std::function<bool(const std::string&, const std::string&)> away;
		std::map<int64_t, std::string> root_paths;
		std::unordered_set<int64_t> came_now;          // files of the library that are there again, after they had gone
		std::unordered_set<int64_t> roots_partly;      // library folders the last scan could not look at everywhere, or that none has looked at
		// What went from its path may lie where nobody can look: files the library knows could not even be listed, or one that came or changed
		// since the last scan cannot be opened. (Not one that was so before: it would hold up every edit for good.)
		bool unseen = false;
		std::unordered_set<int64_t> shut_sizes = {};        // of files that could not be opened just now: what is as large may lie there
	};
	Whereabouts(Library& library, With given) : with(std::move(given)), library_(library) {}

	std::deque<Row> rows;                              // (more come while others are pointed at)
	std::deque<File> files;
	With with;

	// Files that were moved or renamed as they are, which need not be read: sets `holds` of the new files whose bytes are a gone
	// one's. False: cancelled.
	bool by_bytes();
	// Once all rows are there, and by_bytes() is done.
	void begin_reading();
	// A file was read. True: what is in it is known, `holds` or a new recording. False: that shows once all are read (decide), and it is kept here.
	bool read(File& file, FileRecord&& record);
	// Which of the files kept hold which of the recordings that are left. False: cancelled, and nothing is decided.
	bool decide();
	const std::vector<File*>& kept() const { return kept_; }
	std::vector<int64_t> stale;                        // files of the library that hold something else than it knows, though they look as they did

	enum class Same { No, CannotSay, Likely, Yes };    // (Likely: the same silence, or the same few places)
	// Whether the music in a file is that of these, by a signature of each one's kind made of the file now. `now`: one of today's
	// kind, where there is one.
	static std::vector<Same> same_music(const std::vector<const Row*>& rows, const std::string& full, int64_t size, std::string now = {});

private:
	// A file the library knows that nothing happened to, as far as its size and time say.
	struct There {
		Library::FileThere is;
		std::string full, now, made;                   // its signature: where this scan read it; and where it was made to compare
		double seconds = -1;
	};
	using Asked = std::map<There*, std::vector<Row*>>;
	bool sure_of(const Row& row, const File& file) const;
	int far(const Row& row, const File& file) const;
	void pair_up(std::vector<Row*> these, const std::vector<File*>& those);
	void find(Row& row, File& file);
	bool by_music();
	void by_little();
	bool known_elsewhere();
	bool in_copies();
	void by_words();
	void at_their_places();
	bool in_copies_by_words();
	void look_around();
	bool later(const There& t, const Row& row) const;
	std::vector<There*> hints(const Row& row, bool all = false) const;
	bool look_at(const Asked& asked, std::map<std::pair<const Row*, const There*>, Same>& out);
	void copied(Row& row, There& t);
	bool gone(const Row& row) const { return row.is == Row::Is::Gone || (row.is == Row::Is::Sought && !row.here); }
	bool open(const File& file) const { return !file.holds && file.record.problem.empty(); }

	Library& library_;
	std::vector<File*> kept_;
	std::unordered_set<std::string> signatures_, prints_;             // of what is looked for
	std::unordered_set<int64_t> sizes_, lengths_;
	std::deque<There> there_;
	std::unordered_map<std::string, std::vector<There*>> of_bytes_, of_print_;
	std::unordered_multimap<int64_t, There*> of_size_, of_length_;
};

// Many small pieces of work on files, four at a time: on a share each is a question over the network. `name`: which file one is
// about. False: cancelled.
bool in_parallel(size_t count, const std::function<void(size_t)>& each, const std::function<const std::string&(size_t)>& name, const std::function<bool()>& cancelled,
                 const std::function<void(const std::string&)>& looking_at);

// Whether a file came by a later scan than another: then it can be a copy of it, where two that came
// together are two. (Of two from before scans were counted only the time says it, and one long scan can take hours.)
template <class A, class B>
bool came_later(const A& file, const B& than) {
	return file.came > than.came || (file.came == 0 && than.came == 0 && file.added - than.added >= 86400);
}

}  // namespace arietta
