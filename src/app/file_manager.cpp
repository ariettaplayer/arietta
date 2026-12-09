// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/file_manager.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>

#if ARIETTA_HAVE_QTDBUS
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#endif

namespace {

[[maybe_unused]] QString folder_of(const QString& path, bool folder) { return folder ? path : QFileInfo(path).absolutePath(); }

[[maybe_unused]] void open_folder(const QString& folder) { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); }

}  // namespace

#if ARIETTA_HAVE_QTDBUS
void show_in_file_manager(const QString& path, bool folder, const QDBusConnection& bus, std::function<void(const QString& folder)> otherwise) {
	const QString where = folder_of(path, folder);
	if (!bus.isConnected()) {
		otherwise(where);
		return;
	}
	QDBusMessage call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.FileManager1"), QStringLiteral("/org/freedesktop/FileManager1"),
	                                                   QStringLiteral("org.freedesktop.FileManager1"), folder ? QStringLiteral("ShowFolders") : QStringLiteral("ShowItems"));
	// The second argument is a startup id, by which a file manager may come to the front; there
	// is none to give here (on Wayland that would be an activation token of the window's own).
	call << QStringList{QUrl::fromLocalFile(path).toString()} << QString();
	// Asked without waiting: a file manager that is started for it may take seconds to answer.
	auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 10000));
	QObject::connect(watcher, &QDBusPendingCallWatcher::finished, watcher, [watcher, where, otherwise = std::move(otherwise)] {
		const QDBusPendingReply<> reply = *watcher;
		if (reply.isError()) otherwise(where);       // nothing answers: the folder, as the desktop opens folders
		watcher->deleteLater();
	});
}
#endif

void show_in_file_manager(const QString& path, bool folder) {
#if defined(_WIN32)
	// Explorer takes "/select," and the path as two words (with a path that has spaces, too).
	if (folder) QProcess::startDetached(QStringLiteral("explorer.exe"), {QDir::toNativeSeparators(path)});
	else QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
#elif defined(__APPLE__)
	if (folder) open_folder(path);
	else QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"), path});
#elif ARIETTA_HAVE_QTDBUS
	show_in_file_manager(path, folder, QDBusConnection::sessionBus(), open_folder);
#else
	open_folder(folder_of(path, folder));
#endif
}
