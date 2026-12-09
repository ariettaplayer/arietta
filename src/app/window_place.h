// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where the window opens: as it was left (the setting "window"), fitted to the screens there are
// now. Most players keep their window's size, place and whether it filled the screen, and the
// listener expects that; what a first start does is the program's choice.
//   Size: as it was left, made smaller where it would not fit on its screen now. A first start:
//   1280 by 800, made smaller to nine tenths of the screen where that is smaller (a laptop's 1366
//   by 768, or less at a scale of 125 %), never below the window's least size.
//   Place: as it was left, where the system lets a program place its windows (not on Wayland,
//   where the compositor does) and the window's top, where it is taken hold of, is still on a
//   screen (one taken away since leaves it to the system); moved in so that the whole window is
//   on that screen. Otherwise the system places it.
//   Maximized: as it was left. Its place and size are then those it goes back to.
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QVariantMap>
#include <optional>

struct WindowStart {
	QSize size;
	std::optional<QPoint> at;   // nothing: where the system puts it
	bool maximized = false;
};

// `kept`: the setting as window_kept() made it, or empty for a first start. `screens`: the area
// each screen leaves to windows (without task bars and panels), the primary one first.
WindowStart window_start(const QVariantMap& kept, const QList<QRect>& screens, bool can_place, QSize first = {1280, 800}, QSize least = {900, 560});
// What is kept: the window's size when it is neither maximized nor minimized, its place there
// where it is known (`placed`: not for a window that was never seen so, nor where the system
// does not say), and whether it was maximized.
QVariantMap window_kept(const QRect& normal, bool placed, bool maximized);
