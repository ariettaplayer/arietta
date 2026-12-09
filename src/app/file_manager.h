// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A file shown in the system's file manager, chosen there (the row menu's "Show the file"), or
// a folder opened in it ("Show the folder").
//
// Linux and the BSDs: the file managers' common interface on the session bus,
// org.freedesktop.FileManager1 (ShowItems, ShowFolders: Dolphin, Nautilus, Nemo, Thunar, Caja,
// PCManFM-Qt and others answer it); where nothing answers, the folder is opened as the desktop
// opens folders (QDesktopServices). Windows: Explorer with the file chosen ("/select,"). macOS:
// Finder ("open -R").
#include <QString>

#include <functional>

#if ARIETTA_HAVE_QTDBUS
class QDBusConnection;
// The same through `bus`, and `otherwise` with the folder where no file manager answers there
// (the tests give a bus of their own, and nothing is opened on the computer they run on).
void show_in_file_manager(const QString& path, bool folder, const QDBusConnection& bus, std::function<void(const QString& folder)> otherwise);
#endif

// `path`: a file (shown chosen in its folder), or a folder (`folder`: opened).
void show_in_file_manager(const QString& path, bool folder);
