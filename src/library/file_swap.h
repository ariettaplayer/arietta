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
#include <cstdint>
#include <string>

namespace arietta {

// The name of the working copy for a file: in the file's folder (only there can it take the
// file's place in one step), with a dot in front (no scan, no watch and no file manager shows
// it) and with the file's ending (readers go by endings).
std::string working_copy_name(const std::string& path);

// Copies `from` to `to` with its rights, owner, group and extended attributes; what was at
// `to` is replaced. False, and why in `problem`, if any of it cannot be done; nothing is
// left at `to` then.
bool copy_with_everything(const std::string& from, const std::string& to, std::string* problem);

// What has been written of the file is on the disk when this returns true.
bool flush_to_disk(const std::string& path);

// `copy` gets the name `path` in one step (and the folder is brought to the disk).
bool take_place(const std::string& copy, const std::string& path, std::string* problem);

// What tells whether a file is still the one that was looked at: the file system's own number
// for it (another file under the same name has another), its length, when it was last
// written (as a count that is only compared), and how many names it has on its disk.
struct FileMark {
	uint64_t id = 0;
	uint64_t size = 0;
	int64_t written = 0;
	uint64_t names = 1;
	bool operator==(const FileMark&) const = default;
};
bool mark_of(const std::string& path, FileMark& mark);

// Whether a file can be made in this folder and given another name there.
bool folder_takes_files(const std::string& folder);
// Whether this user may write to the file. One that is protected against it is left alone,
// though a copy could take its place all the same: the protection says what its owner wants.
bool may_be_written(const std::string& path);

}  // namespace arietta
