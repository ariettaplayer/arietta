// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/about.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QUrl>
#include <QtGlobal>

#include <sqlite3.h>
#include <taglib/taglib.h>

#include "app/file_manager.h"
#include "engine/output_report.h"
#include "engine/parts.h"
#include "engine/version.h"
#include "release_watch.h"

namespace {

QVariantMap part(const QString& name, const QString& version, const QString& licence, const QString& use) {
	return {{"name", name}, {"version", version}, {"licence", licence}, {"use", use}};
}

}  // namespace

About::About(const QString& library_file, const QString& state_file, const QString& cache, QObject* parent) : QObject(parent) {
	parts_.append(part(QStringLiteral("Qt"), QString::fromLatin1(qVersion()), QStringLiteral("LGPL-3.0-only"), QStringLiteral("window")));
	for (const arietta::Part& p : arietta::engine_parts())
		parts_.append(part(QString::fromStdString(p.name), QString::fromStdString(p.version), QString::fromStdString(p.licence), QString::fromStdString(p.use)));
	parts_.append(part(QStringLiteral("TagLib"), QStringLiteral("%1.%2.%3").arg(TAGLIB_MAJOR_VERSION).arg(TAGLIB_MINOR_VERSION).arg(TAGLIB_PATCH_VERSION),
	                   QStringLiteral("LGPL-2.1-only OR MPL-1.1"), QStringLiteral("tags")));
	parts_.append(part(QStringLiteral("SQLite"), QString::fromLatin1(sqlite3_libversion()), QStringLiteral("blessing"), QStringLiteral("library")));
	parts_.append(part(QStringLiteral("Arietta Sans"), {}, QStringLiteral("OFL-1.1"), QStringLiteral("typeface")));
	parts_.append(part(QStringLiteral("The Unicode Character Database"), {}, QStringLiteral("Unicode-DFS-2016"), QStringLiteral("fold")));

	const std::vector<std::string> lines = arietta::system_lines();
	if (!lines.empty()) {
		system_ = QString::fromStdString(lines.front());
		if (system_.startsWith(QStringLiteral("System: "))) system_ = system_.mid(8);
	}

	const auto place = [&](const QString& what, const QString& path) {
		if (!path.isEmpty()) places_.append(QVariantMap{{"what", what}, {"path", QDir::toNativeSeparators(path)}});
	};
	if (!library_file.isEmpty()) place(QStringLiteral("library"), QFileInfo(library_file).absolutePath());
	if (!state_file.isEmpty()) place(QStringLiteral("state"), QFileInfo(state_file).absolutePath());
	place(QStringLiteral("cache"), cache);
}

QString About::version() const { return QString::fromStdString(arietta::arietta_release()); }

QString About::commit() const {
	// arietta_version() is the version with what `git describe` said of the sources, if anything:
	// "0.4.0 (v0.1.0-282-g1d72670-dirty)", "0.4.0 (v0.4.0)" at a release's tag, "0.4.0
	// (1d72670)" where there is no tag. Of that the commit alone is shown, and whether the sources
	// had changes not committed; a release's tag says nothing the version does not.
	const QString whole = QString::fromStdString(arietta::arietta_version());
	const qsizetype open = whole.indexOf(QLatin1Char('('));
	if (open < 0 || !whole.endsWith(QLatin1Char(')'))) return {};
	const QString described = whole.mid(open + 1, whole.size() - open - 2);
	static const QRegularExpression after_tag(QStringLiteral("-g([0-9a-f]{7,})(-dirty)?$"));
	if (const QRegularExpressionMatch m = after_tag.match(described); m.hasMatch()) return m.captured(1) + m.captured(2);
	static const QRegularExpression tag(QStringLiteral("^v?[0-9]+(\\.[0-9]+)*(-dirty)?$"));
	if (const QRegularExpressionMatch m = tag.match(described); m.hasMatch()) return m.captured(2).isEmpty() ? QString() : QStringLiteral("dirty");
	return described;
}

QString About::address() const { return QStringLiteral(ARIETTA_ADDRESS); }

QString About::mailPage() const {
	const QString subject = QStringLiteral("Arietta %1").arg(commit().isEmpty() ? version() : version() + QStringLiteral(" (") + commit() + QStringLiteral(")"));
	return QStringLiteral("mailto:") + mail() + QStringLiteral("?subject=") + QString::fromLatin1(QUrl::toPercentEncoding(subject));
}

QString About::site() const { return QStringLiteral("https://ariettaplayer.github.io/"); }

QString About::licenceText() const {
	QFile file(QStringLiteral(":/arietta/licence/GPL-3.0-or-later.txt"));
	if (!file.open(QIODevice::ReadOnly)) return {};
	return QString::fromUtf8(file.readAll());
}

bool About::store() const { return from_store(); }

bool About::windows() const {
#ifdef _WIN32
	return true;
#else
	return false;
#endif
}

QString About::details() const {
	QString out = QStringLiteral("Arietta %1").arg(version());
	if (!commit().isEmpty()) out += QStringLiteral(" (%1)").arg(commit());
	out += QLatin1Char('\n');
	if (!system_.isEmpty()) out += system_ + QLatin1Char('\n');
	for (const QVariant& v : parts_) {
		const QVariantMap p = v.toMap();
		if (p.value("version").toString().isEmpty()) continue;   // what says no version says nothing here
		out += p.value("name").toString() + QLatin1Char(' ') + p.value("version").toString() + QLatin1Char('\n');
	}
	return out;
}

void About::copyDetails() const {
	if (QClipboard* clipboard = QGuiApplication::clipboard()) clipboard->setText(details());
}

void About::showPlace(const QString& path) const {
	for (const QVariant& v : places_)
		if (v.toMap().value("path").toString() == path) {
			show_in_file_manager(QDir::fromNativeSeparators(path), true);
			return;
		}
}
