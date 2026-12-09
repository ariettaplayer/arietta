// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tools.h"

#include <QCoreApplication>
#include <QDir>
#include <QProcess>

namespace {

// %f, %d and %% in a word; `named` is set where %f, %F or %d was met.
QString filled(const QString& word, const QString& file, const QString& folder, bool& named) {
	QString out;
	for (qsizetype i = 0; i < word.size(); ++i) {
		if (word[i] != QLatin1Char('%') || i + 1 == word.size()) {
			out += word[i];
			continue;
		}
		const QChar next = word[i + 1];
		if (next == QLatin1Char('f')) {
			out += QDir::toNativeSeparators(file);
			named = true;
		} else if (next == QLatin1Char('d')) {
			out += QDir::toNativeSeparators(folder);
			named = true;
		} else if (next == QLatin1Char('%')) {
			out += QLatin1Char('%');
		} else {
			out += word[i];
			continue;
		}
		++i;
	}
	return out;
}

}  // namespace

bool command_words(const QString& command, QStringList& words) {
	words.clear();
	QString word;
	bool in_word = false;
	QChar quote;                                           // the quote that is open, if any
	for (qsizetype i = 0; i < command.size(); ++i) {
		const QChar c = command[i];
		if (!quote.isNull()) {
			if (c == quote) quote = QChar();
			else if (quote == QLatin1Char('"') && c == QLatin1Char('\\') && i + 1 < command.size() && command[i + 1] == QLatin1Char('"')) word += command[++i];
			else word += c;
		} else if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
			quote = c;
			in_word = true;
		} else if (c.isSpace()) {
			if (in_word) words << word;
			word.clear();
			in_word = false;
		} else {
			word += c;
			in_word = true;
		}
	}
	if (in_word) words << word;
	return quote.isNull();
}

ToolCall tool_call(const QString& command, const QStringList& files, const QString& folder) {
	ToolCall call;
	QStringList words;
	if (!command_words(command, words)) {
		call.error = QCoreApplication::translate("Tools", "A quote in the command is not closed.");
		return call;
	}
	if (words.isEmpty()) {
		call.error = QCoreApplication::translate("Tools", "The command names no program.");
		return call;
	}
	const QString first = files.value(0);
	bool named = false;
	for (qsizetype i = 0; i < words.size(); ++i) {
		const QString& word = words[i];
		if (i > 0 && word == QLatin1String("%F")) {
			for (const QString& f : files) call.arguments << QDir::toNativeSeparators(f);
			named = true;
			continue;
		}
		if (word.contains(QLatin1String("%F"))) {
			call.error = QCoreApplication::translate("Tools", "%F stands for several files and must be a word by itself.");
			return call;
		}
		const QString w = filled(word, first, folder, named);
		if (i == 0) call.program = w;
		else call.arguments << w;
	}
	if (!named)
		for (const QString& f : files) call.arguments << QDir::toNativeSeparators(f);
	return call;
}

bool start_tool(const ToolCall& call, const QString& folder, QString* error) {
	if (!call.error.isEmpty()) {
		if (error) *error = call.error;
		return false;
	}
	QProcess process;
	process.setProgram(call.program);
	process.setArguments(call.arguments);
	process.setWorkingDirectory(folder);
	process.setStandardInputFile(QProcess::nullDevice());
	process.setStandardOutputFile(QProcess::nullDevice());
	process.setStandardErrorFile(QProcess::nullDevice());
	if (process.startDetached()) return true;
	if (error) *error = process.errorString();
	return false;
}
