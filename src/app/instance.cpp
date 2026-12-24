// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/instance.h"

#include "engine/radio.h"   // is_stream_url

#include <algorithm>
#include <cmath>

#include <QDateTime>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QUrl>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>
#include <QStandardPaths>
#include <QThread>

#include "app/playback.h"
#include "app/row_model.h"
#include "engine/speed.h"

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

Instance::~Instance() { stopServing(); }

void Instance::stopServing() {
	if (!server_) return;
	server_->close();
	server_.reset();
	QLocalServer::removeServer(socket_of(base_));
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
		if (request.value("together").toBool()) playback.openTogether(paths, how);
		else playback.openPaths(paths, how);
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
	} else if (what == QLatin1String("seek")) {
		double to = 0;
		if (!playback.playing()) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("nothing plays")}};
		else if (playback.live()) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("a station cannot be jumped in")}};
		else if (!place_asked(request.value("to").toString(), playback.position(), &to))
			answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("\"%1\" is no place: say +10 or -10 (seconds from here), or 83, 1:23 or 1:02:03").arg(request.value("to").toString())}};
		else playback.seek(playback.duration() > 0 ? std::min(to, playback.duration()) : to);
	} else if (what == QLatin1String("volume")) {
		const QString to = request.value("to").toString();
		bool number = false;
		const double db = to.toDouble(&number);
		if (to == QLatin1String("up")) playback.stepVolume(1);
		else if (to == QLatin1String("down")) playback.stepVolume(-1);
		else if (to == QLatin1String("mute")) playback.toggleMute();
		else if (number && std::isfinite(db) && db <= 0) playback.setVolumeDb(std::max(db, -100.0));
		else answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("\"%1\" is no volume: say up, down, mute, or a level in dB, 0 (full) or lower (-12)").arg(to)}};
	} else if (what == QLatin1String("rate")) {
		const int marks = request.value("marks").toInt(-1);
		if (marks < 0 || marks > 5) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("a rating is 0 (none) to 5 marks")}};
		else if (!playback.playing() || playback.trackId() <= 0) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("only a track of the library that plays can be rated")}};
		else playback.rateWhatPlays(marks);
	} else if (what == QLatin1String("speed")) {
		const QString to = request.value("to").toString();
		bool number = false;
		const double speed = to.toDouble(&number);
		if (!playback.speedPossible()) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("this Arietta has no Rubber Band, which changes the speed")}};
		else if (to == QLatin1String("faster")) playback.stepSpeed(1, true);
		else if (to == QLatin1String("slower")) playback.stepSpeed(-1, true);
		else if (to == QLatin1String("as-recorded")) playback.toggleSpeed(true);
		else if (number && speed >= arietta::SpeedSetting::kLowest && speed <= arietta::SpeedSetting::kHighest) playback.setSpeedNow(speed);
		else answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("\"%1\" is no speed: say faster, slower, as-recorded, or a speed from 0.25 to 4").arg(to)}};
	} else if (what == QLatin1String("shuffle") || what == QLatin1String("repeat")) {
		const QString to = request.value("to").toString();
		const QStringList words = what == QLatin1String("shuffle") ? QStringList{"off", "tracks", "albums"} : QStringList{"off", "queue", "track"};
		const int which = (int)words.indexOf(to);
		if (which < 0) answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("say %1").arg(words.join(QStringLiteral(", ")))}};
		else if (what == QLatin1String("shuffle")) playback.setShuffleMode(which);
		else playback.setRepeat(which);
	} else if (what == QLatin1String("queue")) {
		QJsonArray entries;
		RowModel* queue = playback.queue();
		for (int i = 0; i < queue->count(); ++i)
			entries.push_back(QJsonObject{{"id", queue->value(i, "entryId").toLongLong()}, {"title", queue->value(i, "title").toString()},
			                              {"artist", queue->value(i, "artist").toString()}, {"album", queue->value(i, "album").toString()},
			                              {"seconds", queue->value(i, "seconds").toDouble()}});
		answer["entries"] = entries;
		answer["index"] = playback.currentIndex();
	} else if (what == QLatin1String("play-entry") || what == QLatin1String("remove") || what == QLatin1String("move")) {
		// An entry by its place as "queue" lists them (from 1), or by the id "queue" gave it, which
		// stays its own while entries come and go around it.
		RowModel* queue = playback.queue();
		const int count = queue->count();
		qint64 id = 0;
		int place = 0;
		if (request.contains("id")) {
			id = request.value("id").toVariant().toLongLong();
			for (int i = 0; i < count; ++i)
				if (queue->value(i, "entryId").toLongLong() == id) place = i + 1;
		} else {
			place = request.value("entry").toInt();
			if (place >= 1 && place <= count) id = queue->value(place - 1, "entryId").toLongLong();
		}
		const int to = request.value("to").toInt();
		if (place < 1 || place > count || id <= 0) {
			answer = QJsonObject{{"ok", false}, {"error", request.contains("id") ? QStringLiteral("no entry of the queue has the id %1").arg(id)
			                                             : count == 0 ? QStringLiteral("the queue is empty")
			                                             : QStringLiteral("the queue has entries 1 to %1").arg(count)}};
		} else if (what == QLatin1String("move") && (to < 1 || to > count)) {
			answer = QJsonObject{{"ok", false}, {"error", QStringLiteral("an entry can be moved to a place from 1 to %1").arg(count)}};
		} else if (what == QLatin1String("play-entry")) {
			playback.playEntry(id);
		} else if (what == QLatin1String("remove")) {
			playback.removeEntry(id);
		} else {
			playback.moveEntry(id, to - 1);
		}
	} else if (what == QLatin1String("clear")) {
		playback.clearQueue();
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
	answer["version"] = kInterfaceVersion;
	return answer;
}

QString path_given(const QString& name) {
	if (arietta::is_stream_url(name.toStdString())) return name;   // a station, as Playback::pathsOf has it
	const QString path = name.startsWith(QLatin1String("file:")) ? QUrl(name).toLocalFile() : name;
	return path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
}

bool place_asked(const QString& text, double now, double* seconds) {
	const QString t = text.trimmed();
	if (t.isEmpty()) return false;
	bool ok = false;
	if (t.startsWith(QLatin1Char('+')) || t.startsWith(QLatin1Char('-'))) {
		const double by = t.mid(1).toDouble(&ok);
		if (!ok || !std::isfinite(by)) return false;
		*seconds = std::max(0.0, t.startsWith(QLatin1Char('+')) ? now + by : now - by);
		return true;
	}
	// 83, 1:23, 1:02:03 (the seconds may have a fraction).
	double total = 0;
	const QStringList parts = t.split(QLatin1Char(':'));
	if (parts.size() > 3) return false;
	for (int i = 0; i < parts.size(); ++i) {
		const double part = parts[i].toDouble(&ok);
		if (!ok || !std::isfinite(part) || part < 0 || (i > 0 && part >= 60) || (i + 1 < parts.size() && part != std::floor(part))) return false;
		total = total * 60 + part;
	}
	*seconds = total;
	return true;
}

QString describe_queue(const QJsonObject& a) {
	const QJsonArray entries = a.value("entries").toArray();
	if (entries.isEmpty()) return QStringLiteral("The queue is empty.\n");
	const int index = a.value("index").toInt(-1);
	const int width = (int)QString::number(entries.size()).size();
	QString out;
	for (int i = 0; i < entries.size(); ++i) {
		const QJsonObject e = entries[i].toObject();
		const QString artist = e.value("artist").toString(), album = e.value("album").toString();
		const double seconds = e.value("seconds").toDouble();
		QString line = QStringLiteral("%1 %2. %3").arg(i == index ? QStringLiteral("▶") : QStringLiteral(" ")).arg(i + 1, width).arg(e.value("title").toString());
		if (!artist.isEmpty() || !album.isEmpty()) line += QStringLiteral(" · ") + (artist.isEmpty() ? album : album.isEmpty() ? artist : artist + QStringLiteral(" · ") + album);
		if (seconds > 0) line += QStringLiteral(" (%1)").arg(clock_text(seconds));
		out += line + QLatin1Char('\n');
	}
	return out;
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
