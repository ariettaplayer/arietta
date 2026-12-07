// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a listener hands over to be played, by its paths: files, folders, playlist files and cue
// sheets, from a file manager ("open with"), from the command line, or dropped on the window.
//
// - A folder stands for the music in it and in the folders below it, in the order of the names
//   (walk.h says which folders are gone into).
// - A playlist file (M3U) stands for what it names, in its order.
// - A cue sheet stands for the audio files it names; each of them comes as the tracks its sheet
//   gives it, like any album kept in one file.
// - An http or https address is a station (radio.h), and so is each station a station file
//   (.pls) or a playlist names.
// - A disc image comes as the tracks of its stereo area (of its only area, if it has one).
// - What is not music by its name (pictures, booklets) is passed over without a word, so a whole
//   folder's content can be handed over as it is.
//
// A file the library knows comes as the library's track: with its names as shown everywhere
// else, its rating, its measured loudness, and plays counted. Any other file is read the way
// the scan reads files, by the helper processes (probe_pool.h), so that a file that brings its
// reader down costs a helper and not the player; what its tags do not say is taken from its
// name and folder (guess.h). Nothing is written to the library.
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "engine/session.h"
#include "library/library.h"

namespace arietta {

// A track of the library as an entry of the queue.
QueueItem queue_item(const TrackRow& track);
// A station (an http or https address, radio.h) as an entry of the queue, with the name it is
// known by (from a station file or the list of stations; empty: its address's host).
QueueItem station_item(const std::string& url, const std::string& name = {});

struct OpenOptions {
	std::string helper;                // the arietta-probe program; empty: the default
	unsigned workers = 0;
	double seconds_per_file = 60;
	std::function<bool()> cancelled;
};

struct OpenedPaths {
	std::vector<QueueItem> items;      // what to play, in the order it was handed over
	size_t in_library = 0;             // of those, tracks the library knows
	size_t passed_over = 0;            // files that are not music by their names
	std::vector<std::pair<std::string, std::string>> problems;   // a path, and why nothing came of it
	bool cancelled = false;
};

// `library`: where known files are looked up; null: nowhere, every file is read.
OpenedPaths open_paths(Library* library, const std::vector<std::string>& paths, const OpenOptions& options = {});

}  // namespace arietta
