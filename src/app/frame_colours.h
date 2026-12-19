// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The windows' frames (the title bar, its words, the window's edge) in Arietta's own colours,
// where the system lets a program say them. Main.qml hands the colours of the look in use to
// Desktop, which gives them to the program and to each window as it is made.
//
// - Windows: a window's frame is dark or light by the colour scheme Qt is asked for
//   (QStyleHints::setColorScheme; Qt sets the frame of every window it has by that, also when
//   the system's scheme changes, so it is asked of Qt and not set beside it, where Qt would set
//   it back). That is all Windows 10 has. Windows 11 (build 22000 on) also takes the colours
//   themselves: the caption's, its text's and the border's (DWM's attributes, which Qt never
//   sets); Windows 10 refuses those and keeps its dark or light bar.
// - KDE Plasma draws the bar itself (KWin) and takes a colour scheme of the program's own: a file
//   whose path is the application's property KDE_COLOR_SCHEME_PATH, which KDE's platform plugin
//   hands to KWin for each window when the window is made and when the application's palette
//   changes (Wayland: the server decoration palette; X11: the window's _KDE_NET_WM_COLOR_SCHEME).
//   KWin reads the file itself, so it lies in the cache (a Flatpak's cache is a folder of the
//   host too), under a name made of its colours, since KWin keeps what it read by the path.
//   KWin takes the bar's colours from the scheme's header colours (Plasma 5.23 on), from [WM]
//   before that: the file has both.
// - Elsewhere (GNOME and other desktops, a picture without a screen) nothing is said.
#include <QColor>
#include <QString>

class QWindow;

struct FrameColours {
	QColor ground;          // the bar
	QColor text;            // its words
	QColor quiet;           // its words while the window is not in front
	QColor edge;            // the window's edge
	bool light = false;     // a light look
	bool system = true;     // the system's look (the setting "theme"): Qt is asked for no scheme of its own
	bool operator==(const FrameColours&) const = default;
};

// The colour scheme KWin is handed, as the text of its file.
QString kde_colour_scheme(const FrameColours& c);

// For the whole program: the scheme asked of Qt (Windows), the scheme handed to KWin (KDE
// Plasma; its file written into `folder`).
void dress_program(const FrameColours& c, const QString& folder);

// For a window that has been made (its platform window is there): the colours Windows 11 takes.
void dress_window(QWindow* window, const FrameColours& c);
