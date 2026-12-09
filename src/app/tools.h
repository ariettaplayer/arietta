// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Programs of the listener's own in the menus of tracks and albums ("Open in Kid3"): a name and a
// command line, kept in the app's settings ("tools"), set under Settings.
//
// The command line is split into words at spaces; single or double quotes keep spaces in a word
// (inside double quotes, \" is a quote; a backslash is otherwise itself, as in Windows' paths),
// and **no shell runs it**: what a file is called can never become part of a command. In it:
//   %f   the file (of an album: its first)          %F   every file, each a word of its own
//   %d   the folder (of an album: the one above all its files)       %%   a percent sign
// %F stands only as a word by itself; %f and %d may be part of a word ("--file=%f"). A command
// that names none of them gets every file at its end. The program starts in the folder and is
// left to itself: Arietta does not wait for it, nor read what it says.
#include <QString>
#include <QStringList>

struct ToolCall {
	QString program;
	QStringList arguments;
	QString error;                     // set: no call (an empty command, %F inside a word)
};

ToolCall tool_call(const QString& command, const QStringList& files, const QString& folder);

// The words of a command line, as above; false where a quote is left open.
bool command_words(const QString& command, QStringList& words);

// Starts it in `folder`; false and `error` set where it could not be started.
bool start_tool(const ToolCall& call, const QString& folder, QString* error);
