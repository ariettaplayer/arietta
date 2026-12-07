// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "languages.h"

#include <QCoreApplication>
#include <QDir>
#include <QLibraryInfo>
#include <QLocale>
#include <QQmlEngine>
#include <QVariantMap>

// Qt's default way with numbers and dates, set by apply(): the language's own (QML's Qt.locale()
// and QLocale() give it too).
QLocale Languages::locale() {
	return QLocale();
}

Languages::Languages(const QString& chosen, QObject* parent) : QObject(parent), chosen_(chosen) {
	apply();
}

Languages::~Languages() {
	if (own_in_) QCoreApplication::removeTranslator(&own_);
	if (qt_in_) QCoreApplication::removeTranslator(&qt_);
}

void Languages::attach(QQmlEngine* engine) {
	engine_ = engine;
}

QStringList Languages::available() {
	QStringList codes;
	const QStringList files = QDir(QStringLiteral(":/i18n")).entryList({QStringLiteral("arietta_*.qm")}, QDir::Files, QDir::Name);
	for (const QString& file : files) codes.append(file.mid(8, file.size() - 8 - 3));
	if (!codes.contains(QStringLiteral("en"))) codes.append(QStringLiteral("en"));
	codes.removeAll(QStringLiteral("en"));
	codes.prepend(QStringLiteral("en"));
	return codes;
}

QString Languages::resolve(const QString& chosen, const QStringList& system) {
	const QStringList built_in = available();
	if (!chosen.isEmpty() && built_in.contains(chosen)) return chosen;
	for (const QString& language : system) {
		const QString code = language.section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0).toLower();
		if (built_in.contains(code)) return code;
	}
	return QStringLiteral("en");
}

QString Languages::name_of(const QString& code) {
	if (code == QLatin1String("en")) return QStringLiteral("English");
	QString name = QLocale(code).nativeLanguageName();
	if (name.isEmpty()) return code;
	name[0] = name[0].toUpper();
	return name;
}

QVariantList Languages::offered() const {
	QVariantList list;
	for (const QString& code : available()) list.append(QVariantMap{{QStringLiteral("code"), code}, {QStringLiteral("name"), name_of(code)}});
	return list;
}

QString Languages::systemsName() const {
	return name_of(resolve(QString(), QLocale::system().uiLanguages()));
}

void Languages::choose(const QString& code) {
	if (code == chosen_) return;
	chosen_ = code;
	apply();
	if (engine_) engine_->retranslate();
	emit changed(chosen_);
}

void Languages::apply() {
	if (own_in_) QCoreApplication::removeTranslator(&own_);
	if (qt_in_) QCoreApplication::removeTranslator(&qt_);
	own_in_ = qt_in_ = false;
	in_use_ = resolve(chosen_, QLocale::system().uiLanguages());
	// Numbers and dates go as the words do, in that language's usual way. Not the system's: it may
	// mix (English words with a decimal comma from LC_NUMERIC), and the engine's lines (the way to
	// the device, the formats) are English with points: "44,1 kHz" beside them reads as a list.
	QLocale::setDefault(QLocale(in_use_));
	if (own_.load(QStringLiteral(":/i18n/arietta_") + in_use_ + QStringLiteral(".qm"))) own_in_ = QCoreApplication::installTranslator(&own_);
	// Qt's own words (the file dialogs' buttons), where the system has them.
	if (in_use_ != QLatin1String("en") && qt_.load(QLocale(in_use_), QStringLiteral("qt"), QStringLiteral("_"), QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
		qt_in_ = QCoreApplication::installTranslator(&qt_);
}
