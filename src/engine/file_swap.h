// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A changed copy of a file takes the file's place, so that at every moment the name leads
// either to the file as it was or to the file as it is meant to be, never to something half
// written: the copy is made beside the file, it is brought to the disk, and then it is given
// the file's name in one step. A program that has the old file open (a player in the middle
// of it) goes on reading the old one (on Windows, one that has it open may keep the step from
// being taken: see file_swap_windows.cpp).
//
// What the copy must bring along to be the same file to everybody else: its rights, its
// owner and group, and what the file system keeps beside a file (a file manager's own tags
// and ratings; on Windows its access list and its streams). file_swap_posix.cpp and
// file_swap_windows.cpp are the two systems' ways.
//
// A folder is not Arietta's alone: another program, or another Arietta, may write there at the same
// time, and links lead anywhere. So a working file is made where nothing was, under a name nobody can
// know, and is written through the one opening that made it; its name is only looked at again to see
// that it still leads there. Whatever else lies in the folder is never opened for writing or removed.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace arietta {

// A name for a working copy of a file, another one each time: in the file's folder (only there can it
// take the file's place in one step), with a dot in front (no scan, no watch and no file manager shows
// it) and with the file's ending (readers go by endings).
std::string working_copy_name(const std::string& path);
// Whether a name is such a one, for this file.
bool is_working_copy_name(const std::string& name, const std::string& path);
// A name of the same kind for a file that is moved out of the way until it is certain that it may go.
std::string aside_name(const std::string& path);
bool is_aside_name(const std::string& name, const std::string& path);
// The working copies of these very files that an earlier Arietta left beside them when it did not come to its end
// (a power cut): those nobody has written to for a day are removed. Their names are made out of the files' own,
// which nobody else's are, whatever they begin with.
void clear_left_copies(const std::vector<std::string>& paths);

// What tells whether a file is still the one that was looked at: the file system's own number
// for it (another file under the same name has another), its length, when it was last
// written and when anything of it was changed, which nobody can set back (as counts that are only
// compared; FAT has no such second time and says the first again), and how many names it has on its disk.
struct FileMark {
	uint64_t id = 0;
	uint64_t size = 0;
	int64_t written = 0;
	int64_t changed = 0;
	uint64_t names = 1;
	bool operator==(const FileMark&) const = default;
};
bool mark_of(const std::string& path, FileMark& mark);

// A file being made, open for as long as this lives. Unless it has been let go of by leave(), it is
// removed at the end: it, and not what may lie under its name by then.
class WorkingFile {
public:
	// A new, empty file of this name, where there is none (a link that leads nowhere is something too).
	// Null, and why in `problem`, where it cannot be made. `secret`: nobody but its owner may read it.
	static std::unique_ptr<WorkingFile> make(const std::string& name, std::string* problem, bool secret = false);
	// The same with the contents of `from`, its rights, owner, group and extended attributes. If any of it
	// cannot be done, nothing is left.
	static std::unique_ptr<WorkingFile> copy(const std::string& from, const std::string& name, std::string* problem);
	~WorkingFile();
	WorkingFile(const WorkingFile&) = delete;
	WorkingFile& operator=(const WorkingFile&) = delete;

	const std::string& name() const { return name_; }
	// For reading and writing, without a buffer: what is written is the system's to take or refuse at once.
	std::FILE* file() const { return file_; }
	// Whether its name leads to it still.
	bool in_place() const;
	bool mark(FileMark& mark) const;
	// What has been written of it is on the disk when this returns true.
	bool flush();
	// Closed and left where it is, for whoever has its name. False where the closing failed.
	bool leave();

private:
	WorkingFile(std::string name, std::FILE* file);
	std::string name_;
	std::FILE* file_ = nullptr;
};
// The file cut (or grown) to a length, through its opening.
bool cut_to(std::FILE* file, uint64_t bytes);

// A file that one program at a time has open: until it is closed, or the program that opened it ends, whichever way.
class LockedFile {
public:
	// Made where there is none. Null, and why in `problem`, where it cannot be had; `busy`: another has it.
	static std::unique_ptr<LockedFile> open(const std::string& path, bool& busy, std::string* problem);
	~LockedFile();
	LockedFile(const LockedFile&) = delete;
	LockedFile& operator=(const LockedFile&) = delete;
	std::FILE* file() const { return file_; }
	bool flush();
	// Emptied and taken away, and with that let go of.
	void remove();

private:
	LockedFile(std::string path, std::FILE* file);
	std::string path_;
	std::FILE* file_ = nullptr;
};

// What has been written of the file, or changed in the folder, is on the disk when this returns true.
bool flush_to_disk(const std::string& path);
// The file under this name goes. False where it is still there.
bool remove_file(const std::string& path);
// All a file holds as one number in figures (SHA-256); empty where it cannot be read to its end, or is no file.
std::string sum_of(std::FILE* file);
std::string sum_of(const std::string& path);

// `copy` gets the name `path` in one step, in the place of what has it (and the folder is brought to the disk).
bool take_place(const std::string& copy, const std::string& path, std::string* problem);
// The same where nothing has the name: what has come there meanwhile stays, and `copy` where it is. (Where the
// file system can do neither that in one step nor give a file two names, an empty file keeps the name for it.)
enum class Placed { Yes, Taken, No };
Placed take_free_place(const std::string& copy, const std::string& path, std::string* problem);

// Whether a file can be made in this folder and given another name there.
bool folder_takes_files(const std::string& folder);
// Whether this user may write to the file. One that is protected against it is left alone,
// though a copy could take its place all the same: the protection says what its owner wants.
bool may_be_written(const std::string& path);

// For tests: asked before each step that looks at a file or changes a folder ("make", "write", "flush", "look",
// "name", "link", "remove", "lock"), with the file it is about. What it answers, if not 0, is the number of the
// error the step then fails with.
using FileSteps = std::function<int(const char* step, const std::string& path)>;
void watch_file_steps(FileSteps watch);
int file_step(const char* step, const std::string& path);

}  // namespace arietta
