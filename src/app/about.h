// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Which Arietta this is, for the About part of Settings (SettingsPage.qml, `--page
// settings:about`): its version and the commit it was built from, who makes it and where it is,
// its licence (the text is built in), what it is made of with the versions in use (the
// engine's parts, engine/parts.h, and the window's own: Qt, TagLib, SQLite, the typeface), the
// system it runs on, and where it keeps the library, the settings and its copies. `details()`
// is all of it as text for a report of a problem; it names no path, user or computer.
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

class About : public QObject {
	Q_OBJECT
	Q_PROPERTY(QString version READ version CONSTANT)        // "0.4.0"
	Q_PROPERTY(QString commit READ commit CONSTANT)          // "1d72670", "1d72670-dirty", or "" (a release's tarball)
	Q_PROPERTY(QString maker READ maker CONSTANT)            // who makes it, by the name they go by in public
	Q_PROPERTY(QString address READ address CONSTANT)        // the project's public repository
	Q_PROPERTY(QString site READ site CONSTANT)              // its website
	Q_PROPERTY(QString privacyPage READ privacyPage CONSTANT)     // what goes where on the internet, and what is kept
	Q_PROPERTY(QString releasesPage READ releasesPage CONSTANT)   // every release with what is new in it
	Q_PROPERTY(QString problemPage READ problemPage CONSTANT)     // where a problem is reported
	Q_PROPERTY(QString mail READ mail CONSTANT)              // where a problem can be written to without a GitHub account
	Q_PROPERTY(QString mailPage READ mailPage CONSTANT)      // the same as a mailto: address, the version in its subject
	Q_PROPERTY(QString supportPage READ supportPage CONSTANT) // where Arietta can be given something (Liberapay)
	Q_PROPERTY(QVariantList parts READ parts CONSTANT)       // { name, version, licence, use } (use: a key the window puts in words)
	Q_PROPERTY(QString system READ system CONSTANT)          // "Arch Linux (Linux 7.3.8, x86_64)"
	Q_PROPERTY(QVariantList places READ places CONSTANT)     // { what, path } (what: "library", "state", "cache")
	Q_PROPERTY(QString licenceText READ licenceText CONSTANT)
	Q_PROPERTY(bool store READ store CONSTANT)               // installed from the Microsoft Store, which has rules of its own for donations
	Q_PROPERTY(bool windows READ windows CONSTANT)           // the programs as a whole are GPL-3.0-only there (Steinberg's SDK)
public:
	// `library_file`, `state_file` and `cache`: where this start keeps them (empty: nowhere, as in a picture).
	About(const QString& library_file, const QString& state_file, const QString& cache, QObject* parent = nullptr);

	QString version() const;
	QString commit() const;
	QString maker() const { return QStringLiteral("aposhtol"); }
	QString address() const;
	QString site() const;
	QString privacyPage() const { return site() + QStringLiteral("privacy.html"); }
	QString releasesPage() const { return address() + QStringLiteral("/releases"); }
	QString problemPage() const { return address() + QStringLiteral("/issues/new/choose"); }
	QString mail() const { return QStringLiteral("aposhtol@zohomail.eu"); }
	QString mailPage() const;
	QString supportPage() const { return QStringLiteral("https://liberapay.com/aposhtol/donate"); }
	QVariantList parts() const { return parts_; }
	QString system() const { return system_; }
	QVariantList places() const { return places_; }
	QString licenceText() const;
	bool windows() const;
	bool store() const;

	// Version, commit, system and parts with their versions, a line each, in English (whoever
	// reads a report reads it so).
	Q_INVOKABLE QString details() const;
	Q_INVOKABLE void copyDetails() const;
	// A place of `places` in the system's file manager.
	Q_INVOKABLE void showPlace(const QString& path) const;

private:
	QVariantList parts_, places_;
	QString system_;
};
