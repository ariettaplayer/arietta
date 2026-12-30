// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/profiles.h"
#include "app/playback.h"
#include "library/profile_backup.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>

namespace {
QByteArray manifestHash(const QString& path) {
	QFile file(path + "/backup.json");
	QCryptographicHash hash(QCryptographicHash::Sha256);
	if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) return {};
	return hash.result();
}
}

Profiles::Profiles(const QString& library, const QString& state, QObject* parent)
    : QObject(parent), original_(QFileInfo(library).absoluteFilePath()), state_(state) {
	QFile marker(state_ + ".profile");
	if (!state_.isEmpty() && marker.open(QIODevice::ReadOnly)) {
		const auto saved = QJsonDocument::fromJson(marker.readAll()).object();
		const QString id = saved["active"].toString();
		if (saved["original"].toString() == original_ && available(id)) {
			active_ = id;
			previous_ = saved["previous"].toString();
		}
	}
}

Profiles::~Profiles() {
	stop_ = true;
	if (worker_.joinable()) worker_.join();
}

QString Profiles::folder(const QString& id) const { return QFileInfo(original_).absolutePath() + "/profiles/" + id; }

bool Profiles::available(const QString& id) const {
	if (id.isEmpty()) return QFileInfo(original_).isFile();
	if (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id) return false;
	return QFileInfo(folder(id) + "/library.db").isFile() && QFileInfo(folder(id) + "/session.json").isFile();
}

QString Profiles::current() const { return active_.isEmpty() ? original_ : folder(active_) + "/library.db"; }
QString Profiles::state() const { return active_.isEmpty() ? state_ : folder(active_) + "/session.json"; }

void Profiles::fail(const QString& reason) {
	status_ = {{"stage", "failed"}, {"reason", reason}};
	emit changed();
}

void Profiles::run(const QString& action, std::function<arietta::BackupSummary()> work) {
	status_ = {{"stage", action}, {"busy", true}};
	busy_ = true;
	emit changed();
	if (worker_.joinable()) worker_.join();
	worker_ = std::thread([this, action, work = std::move(work)] {
		QVariantMap summary;
		QString error;
		try {
			const arietta::BackupSummary said = work();
			QStringList folders;
			for (const std::string& folder : said.folders) folders << QString::fromStdString(folder);
			summary = {{"tracks", (qlonglong)said.tracks}, {"playlists", (qlonglong)said.playlists}, {"listens", (qlonglong)said.listens},
			           {"track_edits", (qlonglong)said.track_edits}, {"queue", (qlonglong)said.queue}, {"assets", (qlonglong)said.assets},
			           {"folders", folders}};
		} catch (const std::exception& e) {
			error = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, action, summary, error] { finish(action, summary, error); }, Qt::QueuedConnection);
	});
}

void Profiles::backup(const QUrl& parent) {
	if (busy_ || !parent.isLocalFile() || !playback_ || state_.isEmpty()) return;
	if (!playback_->saveForBackup()) return fail(tr("Could not save the session and queue."));
	destination_ = QDir(parent.toLocalFile()).filePath("Arietta backup " + QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss"));
	run("create", [library = current().toStdString(), session = state().toStdString(), to = destination_.toStdString(), this] {
		return arietta::back_up_profile(library, session, to, &stop_);
	});
}

void Profiles::inspect(const QUrl& source) {
	if (busy_ || !source.isLocalFile() || state_.isEmpty()) return;
	source_ = source.toLocalFile();
	manifest_ = manifestHash(source_);
	run("inspect", [from = source_.toStdString()] { return arietta::inspect_backup(from); });
}

void Profiles::cancel() {
	if (busy_) return;
	status_.clear();
	source_.clear();
	candidate_.clear();
	emit changed();
}

void Profiles::restore() {
	if (status_.value("stage") != "preview") return;
	if (manifest_.isEmpty() || manifestHash(source_) != manifest_) return fail(tr("The backup changed. Open it again."));
	candidate_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
	destination_ = folder(candidate_);
	if (!QDir().mkpath(QFileInfo(destination_).absolutePath())) return fail(tr("Could not create the profile folder."));
	run("restore", [from = source_.toStdString(), to = destination_.toStdString(), this] {
		return arietta::restore_backup(from, to, &stop_);
	});
}

void Profiles::finish(const QString& action, const QVariantMap& summary, const QString& error) {
	busy_ = false;
	if (!error.isEmpty()) return fail(error);
	status_ = summary;
	status_["stage"] = action == "inspect" ? "preview" : action == "create" ? "saved" : "restored";
	status_["path"] = action == "inspect" ? source_ : destination_;
	emit changed();
}

bool Profiles::switchProfile(bool undo) {
	if (state_.isEmpty() || busy_) return false;
	if (undo ? !canUndo() : status_.value("stage") != "restored") return false;
	return choose(undo ? previous_ : candidate_);
}

bool Profiles::switchToFirst() { return !state_.isEmpty() && !busy_ && canGoToFirst() && choose(QString()); }

bool Profiles::choose(const QString& id) {
	if (!available(id)) {
		fail(tr("This profile is no longer available."));
		return false;
	}
	QSaveFile marker(state_ + ".profile");
	const auto data = QJsonDocument(QJsonObject{{"original", original_}, {"active", id}, {"previous", active_}}).toJson();
	if (!QDir().mkpath(QFileInfo(state_).absolutePath()) || !marker.open(QIODevice::WriteOnly) || marker.write(data) != data.size() || !marker.commit()) {
		fail(marker.errorString());
		return false;
	}
	return true;
}
