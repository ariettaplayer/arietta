// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QLocale>
#include <QObject>
#include <QString>
#include <QTranslator>
#include <QVariantList>

class QQmlEngine;

// The language of the window. The words are English in the code (qsTr in the QML, tr in the
// app's C++); translations/arietta_<code>.ts hold the others, built into the program as
// :/i18n/arietta_<code>.qm. English has a file of its own too, for the forms of words that
// count ("1 track", "2 tracks"). Qt's own words (file dialogs) come from Qt's translations
// where the system has them.
//
// The choice is a language code, or empty for the system's (the first of the system's
// languages that Arietta has, else English). A change is seen at once: the engine is asked to
// look up every word again (QQmlEngine::retranslate).
//
// The signal path is made into the window's words from the engine's facts (path_words.h). What else the engine says
// (the player's notices, the reports) is not translated yet.
class Languages : public QObject {
	Q_OBJECT
	// [{ code, name }]: the languages Arietta has, each named in itself ("Deutsch"), English first.
	Q_PROPERTY(QVariantList offered READ offered CONSTANT)
	// The choice: a code, or "" for the system's.
	Q_PROPERTY(QString chosen READ chosen NOTIFY changed)
	// The language in use: the choice, or what the system's came to.
	Q_PROPERTY(QString inUse READ inUse NOTIFY changed)
	Q_PROPERTY(QString systemsName READ systemsName CONSTANT)
public:
	explicit Languages(const QString& chosen, QObject* parent = nullptr);
	~Languages() override;

	// The engine whose words follow a change (none: only the translators are put in place).
	void attach(QQmlEngine* engine);

	QVariantList offered() const;
	QString chosen() const { return chosen_; }
	QString inUse() const { return in_use_; }
	// What the system's languages come to, named in itself.
	QString systemsName() const;
	Q_INVOKABLE void choose(const QString& code);

	// The codes of the languages built in.
	static QStringList available();
	// The language for a choice: the choice if it is built in, else the first of `system` that
	// is (a "de-AT" finds "de"), else "en".
	static QString resolve(const QString& chosen, const QStringList& system);
	// A language's name in itself.
	static QString name_of(const QString& code);
	// The locale of the language in use, for the names of days and months.
	static QLocale locale();

signals:
	void changed(const QString& chosen);

private:
	void apply();

	QString chosen_;
	QString in_use_;
	QQmlEngine* engine_ = nullptr;
	QTranslator own_;
	QTranslator qt_;
	bool own_in_ = false;
	bool qt_in_ = false;
};
