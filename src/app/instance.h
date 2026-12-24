// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// One Arietta per listener. A second start (a file opened from the file manager, the app's
// icon clicked again, a command typed in a terminal) does not become a second player beside
// the first: it hands what it was asked for to the one that runs, and leaves.
//
// Two starts are "the same Arietta" when they would keep their queue in the same file: that
// file must not be written by two programs, and a start that names another one (`--state`,
// as the tests do) is a player of its own. The two find each other through two files in the
// folder the system keeps for a user's running programs: a lock that the running one holds
// for as long as it lives (it is told from a leftover of a crashed one by the system's own
// means), and a socket on which it listens. A request is one line of JSON, and so is the
// answer. Only the same user can reach either file.
//
// Nothing here is particular to one system: Qt has locks and local sockets everywhere.
#include <QJsonObject>
#include <QString>

#include <functional>
#include <memory>

class QLocalServer;
class QLockFile;
class Playback;

class Instance {
public:
	// `key`: what two starts share if they are the same Arietta (the file the queue is kept in).
	explicit Instance(const QString& key);
	~Instance();
	Instance(const Instance&) = delete;
	Instance& operator=(const Instance&) = delete;

	// True: this is the one, until this object goes. False: another one runs already.
	bool claim();
	// From now on, what other starts ask arrives at `answer`, in the thread this is called
	// from (it needs the application's event loop). False if the socket cannot be made.
	bool serve(std::function<QJsonObject(const QJsonObject&)> answer);
	// No start is answered any more, though the place is still held: for the time in which this one
	// ends. A start that comes then waits until this object has gone, and is the one itself (Became);
	// answered, it would leave what it was asked for to a program that does nothing with it any more.
	void stopServing();

	// For a start whose claim() failed: hands `request` to whoever holds the lock, once that
	// one listens (it may itself be starting up), and waits for the answer, `ms` at most in
	// all. The holder may also turn out to be nobody's player: another start like this one
	// that only looked and left, or one that died while starting. Then this object takes
	// the place itself (Became), and the request was not handed to anybody.
	enum class Outcome { Answered, Became, Failed };
	Outcome hand_over(const QJsonObject& request, QJsonObject* answer, QString* error = nullptr, int ms = 15000);

	// The same without ever taking the place: for asking a running one from elsewhere (and
	// for the tests). False, and a word in `error`, if no answer came.
	static bool ask(const QString& key, const QJsonObject& request, QJsonObject* answer, QString* error = nullptr, int ms = 15000);

private:
	QString base_;
	std::unique_ptr<QLockFile> lock_;
	std::unique_ptr<QLocalServer> server_;
};

// What another start may ask of the one that runs, carried out on its `Playback`:
//   {"do": "open", "paths": [...], "how": 0 | 1 | 2, "together": bool}    as Playback::openPaths,
//                    or openTogether where "together" is true
//   {"do": "play" | "pause" | "play-pause" | "stop" | "next" | "previous"}
//   {"do": "show"}       bring the window to the front
//   {"do": "quit"}
//   {"do": "what"}       what plays: answered with title, artist, album, position, duration,
//                        source, path, and whether it plays or is paused
// "token", in any of them, is what the desktop gave the asking program to prove that the
// listener just did something there (without it a window may not come to the front by
// itself). The answer always says "ok", and "error" if it is not.
struct RemoteDoors {
	std::function<void(const QString& token)> show;
	std::function<void()> quit;
	// What this Arietta was started as (`program_mark()` at its start). A later start says what it
	// is; if that is another program (a newer one built or installed since), the listener is
	// told: what they started just now is not what runs. Without this, a rebuilt or updated
	// Arietta started while the old one ran was the old one, in silence.
	QString program;
};
// The program file of this process as it is now: its size and time, as a word to compare.
QString program_mark();
// Carries out a request: "open" (paths, how), "show", "play", "pause", "play-pause", "stop",
// "next", "previous", "quit", "what" (what plays), "queue" (its entries: id, title, artist,
// album, seconds, and "index", the one heard), "play-entry", "remove" ("entry": its place from 1,
// or "id"), "move" (the same, and "to": the place it is to have), "clear", "seek" ("to": "+10" or "-10" seconds from where it is,
// or a place, "83", "1:23", "1:02:03"), "volume" ("to": "up", "down" by 3 dB as the keys do,
// "mute" (and back), or a level in dB, 0 or lower), "rate" ("marks": 0 to 5, what plays),
// "speed" ("to": "faster", "slower", "as-recorded" (and back to what was set), or a speed,
// 0.25 to 4; of the kind that plays: music or talk), "shuffle" ("to": "off", "tracks",
// "albums"), "repeat" ("to": "off", "queue", "track").
QJsonObject carry_out(Playback& playback, const QJsonObject& request, const RemoteDoors& doors);
// The interface's version, in every answer (docs/control.md): raised when something a program
// may rely on changes; what is only added leaves it as it is.
constexpr int kInterfaceVersion = 1;
// What "what" and "queue" answered, as lines for a terminal.
QString describe_what(const QJsonObject& answer);
QString describe_queue(const QJsonObject& answer);
// A place to seek to, from what --seek says and where what plays is now: false if it says none.
bool place_asked(const QString& text, double now, double* seconds);
// What a name given on the command line (or by a file manager) is to be handed over as: a file's
// whole name, the name of the file an address "file:..." means, or a station's address as it is.
QString path_given(const QString& name);
