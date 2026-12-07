// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/instance.h"

#include <algorithm>

#include <QDateTime>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>
#include <QStandardPaths>
#include <QThread>

#include "app/playback.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

// Where the lock and the socket of one Arietta lie, without their endings. Short, because the
// name of a socket may only be about a hundred bytes long. On Windows the user's own folder for
// passing things (Qt's "runtime" folder there is the home folder), and a socket is a pipe whose
// name is no path.
QString mark_for(const QString& key) {
	return QStringLiteral("arietta-") + QString::fromLatin1(QCryptographicHash::hash(QFileInfo(key).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1).toHex().left(16));
}

QString base_for(const QString& key) {
#ifdef _WIN32
	const QString dir = QDir::tempPath();
#else
	QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
	if (dir.isEmpty()) dir = QDir::tempPath();
#endif
	return dir + QLatin1Char('/') + mark_for(key);
}

QString socket_of(const QString& base) {
#ifdef _WIN32
	return QFileInfo(base).fileName();
#else
	return base + QStringLiteral(".socket");
#endif
}

QString clock_text(double seconds) {
	const int whole = (int)std::max(0.0, seconds);
	return whole >= 3600 ? QStringLiteral("%1:%2:%3").arg(whole / 3600).arg(whole / 60 % 60, 2, 10, QLatin1Char('0')).arg(whole % 60, 2, 10, QLatin1Char('0'))
	                     : QStringLiteral("%1:%2").arg(whole / 60).arg(whole % 60, 2, 10, QLatin1Char('0'));
}

}  // namespace

Instance::Instance(const QString& key) : base_(base_for(key)) {}

Instance::~Instance() {
	if (server_) {
		server_->close();
		QLocalServer::removeServer(socket_of(base_));
	}
}

bool Instance::claim() {
	if (lock_) return true;
	auto lock = std::make_unique<QLockFile>(base_ + QStringLiteral(".lock"));
	// Held for as long as the app runs, which may be weeks: a lock is a leftover only when the
	// program that made it is gone, never because it is old.
	lock->setStaleLockTime(0);
	if (!lock->tryLock(0)) return false;
	lock_ = std::move(lock);
	return true;
}

bool Instance::serve(std::function<QJsonObject(const QJsonObject&)> answer) {
	if (!lock_) return false;
	server_ = std::make_unique<QLocalServer>();
	server_->setSocketOptions(QLocalServer::UserAccessOption);
	QLocalServer::removeServer(socket_of(base_));            // what a crashed one left behind
	QLocalServer* server = server_.get();
	// Before listening: on Windows a start that is already knocking is let in, and announced,
	// inside listen() (found under Wine: a later start that waited for this one was never answered).
	QObject::connect(server, &QLocalServer::newConnection, server, [server, answer = std::move(answer)] {
		while (QLocalSocket* asking = server->nextPendingConnection()) {
			QObject::connect(asking, &QLocalSocket::disconnected, asking, &QObject::deleteLater);
			QObject::connect(asking, &QLocalSocket::readyRead, asking, [asking, answer] {
				if (!asking->canReadLine()) {
					if (asking->bytesAvailable() > (1 << 22)) asking->abort();     // no request is that long
					return;
				}
				const QJsonDocument request = QJsonDocument::fromJson(asking->readLine());
				// The answer may end the program ("quit"): the socket is looked at again only if it is still there.
				const QPointer<QLocalSocket> still(asking);
				QJsonObject said = request.isObject() ? answer(request.object()) : QJsonObject{{"ok", false}, {"error", "not a request"}};
				if (!still) return;
				asking->write(QJsonDocument(said).toJson(QJsonDocument::Compact) + '\n');
				asking->flush();
				asking->disconnectFromServer();
			});
			// It may have written before anybody listened for it.
			if (asking->bytesAvailable() > 0) emit asking->readyRead();
		}
	});
	if (!server_->listen(socket_of(base_))) {
		server_.reset();
		return false;
	}
	return true;
}

namespace {

const QString kNoAnswer = QStringLiteral("Arietta runs, but does not answer.");

// The request over a socket that is connected, and the answer back. A request is sent once:
// whatever happens after that, it is not sent again (the one that runs may have acted on it).
bool exchange(QLocalSocket& asking, const QJsonObject& request, QJsonObject* answer, QString* error, const QDeadlineTimer& deadline) {
	const auto fail = [&](const QString& why) {
		if (error) *error = why;
		return false;
	};
	asking.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
	asking.flush();
	while (!asking.canReadLine()) {
		if (deadline.hasExpired()) return fail(kNoAnswer);
		if (!asking.waitForReadyRead((int)std::clamp<qint64>(deadline.remainingTime(), 1, 1000)) && asking.state() != QLocalSocket::ConnectedState && !asking.canReadLine()) {
			// Gone without an answer: that is what "quit" looks like when the program was quick about it.
			if (request.value("do").toString() == QLatin1String("quit")) {
				if (answer) *answer = QJsonObject{{"ok", true}};
				return true;
			}
			return fail(QStringLiteral("Arietta went away before it answered."));
		}
	}
	const QJsonDocument said = QJsonDocument::fromJson(asking.readLine());
	if (!said.isObject()) return fail(QStringLiteral("Arietta's answer could not be read."));
	if (answer) *answer = said.object();
	return true;
}

// One try to reach the one that listens.
bool reach(QLocalSocket& asking, const QString& socket, const QDeadlineTimer& deadline) {
	asking.connectToServer(socket);
	if (asking.waitForConnected((int)std::clamp<qint64>(deadline.remainingTime(), 1, 500))) return true;
	asking.abort();
	return false;
}

}  // namespace

bool Instance::ask(const QString& key, const QJsonObject& request, QJsonObject* answer, QString* error, int ms) {
	const QString socket = socket_of(base_for(key));
	const QDeadlineTimer deadline(ms);
	QLocalSocket asking;
	// The one that runs may have only just started and not be listening yet.
	while (!reach(asking, socket, deadline)) {
		if (deadline.hasExpired()) {
			if (error) *error = kNoAnswer;
			return false;
		}
		QThread::msleep(50);
	}
	return exchange(asking, request, answer, error, deadline);
}

Instance::Outcome Instance::hand_over(const QJsonObject& request, QJsonObject* answer, QString* error, int ms) {
	const QString socket = socket_of(base_);
	const QDeadlineTimer deadline(ms);
#ifdef _WIN32
	// Windows lets a program in the background bring its window to the front only if the one the
	// listener just started allows it. This start is that one; the Arietta that runs wrote its
	// process number into the lock.
	{
		qint64 pid = 0;
		QString host, program;
		if (QLockFile(base_ + QStringLiteral(".lock")).getLockInfo(&pid, &host, &program) && pid > 0) AllowSetForegroundWindow((DWORD)pid);
	}
#endif
	QLocalSocket asking;
	while (!reach(asking, socket, deadline)) {
		// Nobody listens. If nobody holds the lock any more either, there was no player behind it.
		if (claim()) return Outcome::Became;
		if (deadline.hasExpired()) {
			if (error) *error = kNoAnswer;
			return Outcome::Failed;
		}
		QThread::msleep(50);
	}
	return exchange(asking, request, answer, error, deadline) ? Outcome::Answered : Outcome::Failed;
}

QString program_mark() {
	const QFileInfo program(QCoreApplication::applicationFilePath());
	return program.exists() ? QStringLiteral("%1:%2").arg(program.size()).arg(program.lastModified().toMSecsSinceEpoch()) : QString();
}

QJsonObject carry_out(Playback& playback, const QJsonObject& request, const RemoteDoors& doors) {
	const QString what = request.value("do").toString();
	const QString token = request.value("token").toString();
	QJsonObject answer{{"ok", true}};
	// Started just now as another program than the one that runs: said here and there.
	const QString theirs = request.value("program").toString();
	if (!theirs.isEmpty() && !doors.program.isEmpty() && theirs != doors.program) {
		answer["other"] = true;
		if (what != QLatin1String("quit"))
			playback.tellListener(QStringLiteral("A newer Arietta has been built or installed since this one was started, and this one is still the old one. Quit it (Ctrl+Q) and start Arietta again to use the new one."));
	}
	if (what == QLatin1String("open")) {
		QStringList paths;
		for (const QJsonValue& path : request.value("paths").toArray()) paths.push_back(path.toString());
		const int how = std::clamp(request.value("how").toInt(), 0, 2);
		playback.openPaths(paths, how);
		// Music opened to be heard now: the window comes forward with it. Added to the queue: it stays where it is.
		if (how == 0 && doors.show) doors.show(token);
	} else if (what == QLatin1String("show")) {
		if (doors.show) doors.show(token);
	} else if (what == QLatin1String("play")) {
		if (!playback.playing() || playback.paused()) playback.togglePause();
	} else if (what == QLatin1String("pause")) {
		if (playback.playing() && !playback.paused()) playback.togglePause();
	} else if (what == QLatin1String("play-pause")) {
		playback.togglePause();
	} else if (what == QLatin1String("stop")) {
		playback.stop();
	} else if (what == QLatin1String("next")) {
		playback.next();
	} else if (what == QLatin1String("previous")) {
		playback.previous();
	} else if (what == QLatin1String("quit")) {
		if (doors.quit) doors.quit();
	} else if (what == QLatin1String("what")) {
		answer["playing"] = playback.playing();
		answer["paused"] = playback.paused();
		answer["waiting"] = playback.waiting();
		answer["title"] = playback.title();
		answer["artist"] = playback.artist();
		answer["album"] = playback.albumTitle();
		answer["position"] = playback.position();
		answer["duration"] = playback.duration();
		answer["source"] = playback.sourceText();
		answer["path"] = playback.pathText();
		answer["queue"] = playback.queue()->count();
		answer["index"] = playback.currentIndex();
	} else {
		answer["ok"] = false;
		answer["error"] = QStringLiteral("this Arietta does not know what \"%1\" asks of it").arg(what);
	}
	return answer;
}

QString describe_what(const QJsonObject& a) {
	const bool playing = a.value("playing").toBool(), waiting = a.value("waiting").toBool();
	if (!playing && !waiting) return QStringLiteral("Nothing plays.\n");
	QString out = QStringLiteral("%1: %2\n").arg(!playing ? QStringLiteral("Stopped at") : a.value("paused").toBool() ? QStringLiteral("Paused") : QStringLiteral("Playing"), a.value("title").toString());
	const QString artist = a.value("artist").toString(), album = a.value("album").toString();
	if (!artist.isEmpty() || !album.isEmpty())
		out += QStringLiteral("  %1\n").arg(artist.isEmpty() ? album : album.isEmpty() ? artist : artist + QStringLiteral(" · ") + album);
	const double duration = a.value("duration").toDouble();
	out += QStringLiteral("  %1%2, track %3 of %4 in the queue\n")
	           .arg(clock_text(a.value("position").toDouble()), duration > 0 ? QStringLiteral(" of ") + clock_text(duration) : QString())
	           .arg(a.value("index").toInt() + 1)
	           .arg(a.value("queue").toInt());
	if (!a.value("source").toString().isEmpty()) out += QStringLiteral("  %1\n").arg(a.value("source").toString());
	if (!a.value("path").toString().isEmpty()) out += QStringLiteral("  %1\n").arg(a.value("path").toString());
	return out;
}
