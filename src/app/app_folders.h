// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where the app keeps what is its own apart from the library (library/paths.h): the state file
// (the queue, the place, the settings; the queue in a file beside it) and copies it can make
// again (the cache: small pictures, what was looked up, discs' names).
//   Linux and the BSDs: $XDG_STATE_HOME/arietta/session.json (~/.local/state) and
//                       $XDG_CACHE_HOME/arietta (~/.cache).
//   Windows: %LOCALAPPDATA%\Arietta\session.json and %LOCALAPPDATA%\Arietta\cache, beside the
//            library; XDG_STATE_HOME and XDG_CACHE_HOME where they are set (the tests set them).
// Until 0.2 Windows had the folders of Linux in the user's own folder.
#include <QString>

QString default_state_file();
QString cache_folder();

// What an Arietta before 0.2 kept under `home` on Windows (.local/state/arietta: the state and
// the queue; .cache/arietta) moved to the places of today: the folder of `state_file` and
// `cache`. Only what is not there already; the folders left empty are taken away. Returns what
// was moved, as words for the terminal (nothing where nothing was there).
QString bring_along_older_folders(const QString& home, const QString& state_file, const QString& cache);
