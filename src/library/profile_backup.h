// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A listener's profile backed up into a new folder, looked at, and restored into another new
// folder (docs/backup.md). What goes: a copy of the library made by SQLite (VACUUM INTO), the
// state file with only what belongs to no one computer (the place, the volume, the language, the
// presets: never an output, its permissions, a sign-in or a phone's key), the queue, and the
// folders beside the library of what was kept (equalisers, corrections, pictures, lyrics). A
// manifest (backup.json) names every file with its SHA-256, so that a backup changed or damaged
// since is refused before anything is restored. Nothing is ever written over: each is made in a
// hidden folder beside its place and renamed into it when whole. A linked file or folder among
// what is kept is refused (it could lead anywhere).
// Written in C++ so that it needs nothing installed (the first version was a Python script);
// its folders are the same, and it reads that one's backups. The script took no backup of a
// library of schema 19, nor one with the settings added since.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace arietta {

class BackupError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

struct BackupSummary {
	int64_t tracks = 0, playlists = 0, listens = 0, track_edits = 0, queue = 0, assets = 0;
	std::vector<std::string> folders;          // the library's music folders, by name
	std::string json() const;                  // as the command line prints it
};

// The library's schemas a backup is made of and restored from (19 added editions and booklets,
// nothing of what is read here changed).
bool backup_takes_schema(int version);

// The app's settings (the state file's "settings") a backup takes along, and those it leaves
// behind on purpose. Every setting the app keeps is in one of the two
// (App.EverySettingIsTakenAlongOrLeftBehindOnPurpose): until 2026-12-17 a setting added later
// (rows closer together, the picture's colour behind "now playing", how the albums and tracks are
// shown) was dropped from every backup without a word.
std::span<const char* const> settings_taken_along();
std::span<const char* const> settings_left_behind();

// Each throws BackupError with the reason, leaving nothing behind. `stop`, where given, is
// looked at between files (the reason is then "Stopped").
BackupSummary back_up_profile(const std::filesystem::path& library, const std::filesystem::path& state,
                              const std::filesystem::path& destination, const std::atomic<bool>* stop = nullptr);
BackupSummary inspect_backup(const std::filesystem::path& folder);
BackupSummary restore_backup(const std::filesystem::path& backup, const std::filesystem::path& destination,
                             const std::atomic<bool>* stop = nullptr);

// The library and state file the default profile is now: where the window has switched to a
// restored profile (`<state>.profile`, src/app/profiles.h), that one's.
// The library file of the listener's own programs where none is named: the one the window shows.
std::string library_in_use(bool make_folder = true);
std::pair<std::filesystem::path, std::filesystem::path> selected_profile(const std::filesystem::path& library,
                                                                         const std::filesystem::path& state);
// The app's state file where nothing else is named (src/app/app_folders.h says the same).
std::filesystem::path default_state_path();

}  // namespace arietta
