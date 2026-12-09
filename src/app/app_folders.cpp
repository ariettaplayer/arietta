// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/app_folders.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace {

#ifdef _WIN32
QString local_data() {
	const QString local = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
	return (local.isEmpty() ? QDir::tempPath() : local) + QStringLiteral("/Arietta");
}
#endif

// `from` into `to` (a file or a whole folder), by renaming where it can, else copying a file.
bool move(const QString& from, const QString& to) {
	QDir().mkpath(QFileInfo(to).absolutePath());
	if (QDir().rename(from, to)) return true;
	if (QFileInfo(from).isFile() && QFile::copy(from, to)) {
		QFile::remove(from);
		return true;
	}
	return false;
}

}  // namespace

QString default_state_file() {
	const QString xdg = qEnvironmentVariable("XDG_STATE_HOME");
#ifdef _WIN32
	if (xdg.isEmpty()) return local_data() + QStringLiteral("/session.json");
	return xdg + QStringLiteral("/arietta/session.json");
#else
	return (xdg.isEmpty() ? QDir::homePath() + QStringLiteral("/.local/state") : xdg) + QStringLiteral("/arietta/session.json");
#endif
}

QString cache_folder() {
	const QString xdg = qEnvironmentVariable("XDG_CACHE_HOME");
#ifdef _WIN32
	if (xdg.isEmpty()) return local_data() + QStringLiteral("/cache");
	return xdg + QStringLiteral("/arietta");
#else
	return (xdg.isEmpty() ? QDir::homePath() + QStringLiteral("/.cache") : xdg) + QStringLiteral("/arietta");
#endif
}

QString bring_along_older_folders(const QString& home, const QString& state_file, const QString& cache) {
	QString said;
	const QString old_state = home + QStringLiteral("/.local/state/arietta");
	const QString new_state = QFileInfo(state_file).absolutePath();
	if (QFileInfo(old_state).isDir() && !QFileInfo::exists(state_file)) {
		int moved = 0;
		for (const QFileInfo& f : QDir(old_state).entryInfoList(QDir::Files | QDir::Hidden))
			if (!QFileInfo::exists(new_state + QLatin1Char('/') + f.fileName()) && move(f.absoluteFilePath(), new_state + QLatin1Char('/') + f.fileName())) ++moved;
		if (moved) said += QStringLiteral("arietta: the queue and the settings were moved from %1 to %2\n").arg(QDir::toNativeSeparators(old_state), QDir::toNativeSeparators(new_state));
	}
	const QString old_cache = home + QStringLiteral("/.cache/arietta");
	if (QFileInfo(old_cache).isDir() && !QFileInfo::exists(cache) && move(old_cache, cache))
		said += QStringLiteral("arietta: the copies of pictures were moved from %1 to %2\n").arg(QDir::toNativeSeparators(old_cache), QDir::toNativeSeparators(cache));
	// What is left empty goes; nothing that holds anything.
	for (const QString& empty : {old_state, home + QStringLiteral("/.local/state"), home + QStringLiteral("/.local"), old_cache, home + QStringLiteral("/.cache")})
		QDir().rmdir(empty);
	return said;
}
