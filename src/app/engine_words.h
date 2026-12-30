// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the engine says in the bar (the player's notices, and why something went wrong) in the window's language. The engine
// says it in English, for the command line and the logs as well; here is each of those sentences once more, with %1, %2 for
// what is put in, and a sentence that fits one of them is said by its translation. What is put in is a name, a number with
// its unit, or another such sentence (the reason in "output failed: ..."). What fits none is shown as it came: English is
// better than nothing. Nothing is decided by the words, they are only shown.
//
// A sentence changed or added in the engine: EngineWords.* in the tests say what is missing here, and what is here and no
// longer there.
#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <string>

class EngineWords {
	Q_DECLARE_TR_FUNCTIONS(EngineWords)
public:
	static QString of(const QString& said);
	static QString of(const std::string& said) { return of(QString::fromStdString(said)); }
	// The sentences known here, in English (for the tests).
	static QStringList known();
};
