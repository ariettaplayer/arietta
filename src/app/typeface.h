// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The window's own typeface, Arietta Sans, which the program carries (branding/font). The app loads it before
// its window is made, and so do the window's tests: they would measure words in whatever face the computer has.

#include <QFontDatabase>
#include <QString>
#include <QStringList>

// Loads its three weights; gives the names of those that could not be.
inline QStringList load_typeface() {
	QStringList missing;
	for (const char* weight : {"Light", "Regular", "Bold"})
		if (QFontDatabase::addApplicationFont(QStringLiteral(":/arietta/branding/font/AriettaSans-%1.ttf").arg(QLatin1String(weight))) < 0) missing << QLatin1String(weight);
	return missing;
}
