// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta: the desktop app.
//
//   arietta [FILE...] [--library FILE] [--target OUTPUT | --direct DEVICE | --silent] [--dop]
//     FILE...            music to play now: files, folders, playlist files, cue sheets
//     --queue            ... put at the end of the queue instead
//     --queue-next       ... or behind what is being heard
//     --silent           play into nothing (no sound is made): for trying the app out
//     --state FILE       where the queue and the place in it are kept between starts (default:
//                        ~/.local/state/arietta/session.json; on Windows
//                        %LOCALAPPDATA%\Arietta\session.json: app_folders.h)
//     --no-mpris         do not appear to the desktop as a media player
//   There is one Arietta per listener (instance.h): started while it runs, this program hands
//   the files to the one that runs, or brings its window to the front, and leaves. The same way
//   the one that runs is told what to do from a terminal, a script or a key of one's own:
//     --play-pause, --play, --pause, --stop, --next, --previous
//     --show             bring its window to the front
//     --what             print what plays
//     --list-queue       print the queue
//     --seek PLACE       +10, -10 (seconds from where it is), 83, 1:23
//     --volume V         up, down (3 dB), mute (and back), or a level in dB: 0, -12
//     --rate MARKS       0 to 5, what plays
//     --speed S          faster, slower, as-recorded (and back), or 0.25 to 4 (of music or talk, as what plays is)
//     --shuffle HOW      off, tracks, albums
//     --repeat HOW       off, queue, track
//     --play-entry N     play the Nth entry of the queue (as --list-queue numbers them)
//     --remove N         take it out of the queue
//     --move N,M         move the Nth entry to place M
//     --clear-queue      empty the queue
//     --json             with any of these: the answer as JSON, for programs (docs/control.md)
//     --quit
//   (--play, --play-pause and --show start Arietta if it does not run; the others then say so.)
//   For looking at the app without a screen (used to check its looks while it is being made):
//     --shot FILE        draw the window into a PNG file after a moment and leave
//                        (ARIETTA_SHOT_CARD=1: on the screen the surroundings name, drawn the
//                        way a window is; for pictures of what a graphics card draws, made on a
//                        screen nobody sees, as tools/dev_run.sh --hidden-screen sets one up)
//     --shot-after N     ... after N seconds instead (pictures of something that moves)
//     --page NAME        with --shot: albums, artists, playlists, folders, queue, listening, settings
//                        (or settings:general, :library, :output, :sound, :ratings), disc (the
//                        CD in the drive; ARIETTA_CD_DRIVES names an image for it), album:N,
//                        artist:N, playlist:N, folder:KEY, search:WORDS, choose (the question "into
//                        which playlist?"), now, lyrics ("Now playing" with the song's words),
//                        mini (the mini player, in the full window's place),
//                        names:N (what album N is called; names:N:write with the question
//                        about writing it into the files asked, names:N:lookup with the
//                        album looked up: only with a catalogue of a test's own, see below)
//     --play-album N     start album N of the library at once (with --shot: use --silent)
//     --size WxH         the size of the window
//     --quit-after N     leave after N seconds (for tests that talk to the running app)
//     --drop PATH        a second after the start, drop this on the window as a file manager
//                        would (for tests: it goes the way a real drop goes, through the window)
#ifdef _WIN32
#include <windows.h>
#endif

#include "app/profiles.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QProcess>
#include <QDropEvent>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScreen>
#include <QSGRendererInterface>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "app/about.h"
#include "cli/terminal.h"
#include "app/app_folders.h"
#include "app/window_place.h"
#include "app/cover_provider.h"
#include "app/desktop.h"
#include "app/instance.h"
#include "app/library_store.h"
#include "app/discs.h"
#include "app/ripper.h"
#include "library/rip_drives.h"
#include "app/languages.h"
#include "app/lastfm.h"
#include "app/listenbrainz.h"
#include "app/release_watch.h"
#include "app/servers.h"
#include "app/station_finder.h"
#include "app/stay_awake.h"
#include "app/system_media.h"
#include "app/lyrics_lookup.h"
#include "app/headphone_lookup.h"
#include "app/lookup_client.h"
#include "app/playback.h"
#include "app/remote.h"
#include "app/typeface.h"
#include "engine/system_audio.h"
#include "engine/upnp_output.h"
#include "engine/version.h"
#include "library/paths.h"
#if ARIETTA_HAVE_QTDBUS
#include "app/mpris.h"
#endif

#ifdef Q_OS_UNIX
// The window (the QML module "Arietta"), built as a library of its own (CMakeLists.txt).
Q_IMPORT_QML_PLUGIN(AriettaPlugin)

namespace {

int quit_pipe[2] = {-1, -1};

void told_to_quit(int) {
	const char one = 1;
	[[maybe_unused]] const ssize_t n = ::write(quit_pipe[1], &one, 1);
}

// Ctrl+C in a terminal, the end of the desktop session, a plain "kill": the app closes the way it
// does when its window is closed, with the queue written down and the library closed. A signal
// handler may do next to nothing, so it only writes a byte that the app's own loop reads. Told a
// second time, the app goes at once.
void quit_when_told(QCoreApplication& app) {
	if (::pipe(quit_pipe) != 0) return;
	auto* told = new QSocketNotifier(quit_pipe[0], QSocketNotifier::Read, &app);
	QObject::connect(told, &QSocketNotifier::activated, &app, [told] {
		told->setEnabled(false);
		QCoreApplication::quit();
	});
	struct sigaction action {};
	action.sa_handler = told_to_quit;
	action.sa_flags = SA_RESETHAND | SA_RESTART;
	sigemptyset(&action.sa_mask);
	for (const int signal : {SIGINT, SIGTERM, SIGHUP}) sigaction(signal, &action, nullptr);
}

}  // namespace
#endif

namespace {

// What this start was asked for, apart from being the app.
struct Asked {
	QStringList paths;                 // music handed over, as full paths
	int how = 0;                       // 0: play it now, 1: at the queue's end, 2: behind what is heard
	bool together = false;             // one of several opened at once (Playback::openTogether)
	QString command;                   // "play-pause", "next" ...; empty: none
	QString value;                     // what a command with a value says ("+10" for "seek")
	bool json = false;                 // the answer printed as it came, for programs
};

// Somebody else holds the lock: the Arietta that runs gets what this start was asked for.
// Returns what the program ends with; or -1 if there was no Arietta behind the lock after all
// (see Instance::hand_over) and this start holds it now.
int hand_over(Instance& instance, const Asked& asked) {
	QJsonObject request;
	if (!asked.paths.isEmpty()) request = QJsonObject{{"do", "open"}, {"paths", QJsonArray::fromStringList(asked.paths)}, {"how", asked.how}, {"together", asked.together}};
	else request["do"] = asked.command.isEmpty() ? QStringLiteral("show") : asked.command;
	if (asked.command == QLatin1String("rate")) {
		bool number = false;
		const int marks = asked.value.toInt(&number);
		request["marks"] = number ? marks : -1;
	} else if (asked.command == QLatin1String("play-entry") || asked.command == QLatin1String("remove") || asked.command == QLatin1String("move")) {
		// Places in the queue as --list-queue numbers them; for --move two: FROM,TO.
		const QStringList parts = asked.value.split(QLatin1Char(','));
		bool number = false, also = true;
		const int place = parts.value(0).trimmed().toInt(&number);
		const int to = parts.size() > 1 ? parts[1].trimmed().toInt(&also) : 0;
		if (!number || !also || parts.size() != (asked.command == QLatin1String("move") ? 2 : 1)) {
			std::fprintf(stderr, "arietta: --%s takes %s, as --list-queue numbers the queue\n", qPrintable(asked.command),
			             asked.command == QLatin1String("move") ? "two places, FROM,TO (3,1 moves the third entry to the top)" : "a place in the queue (1 is the first)");
			return 1;
		}
		request["entry"] = place;
		if (asked.command == QLatin1String("move")) request["to"] = to;
	} else if (!asked.value.isEmpty()) {
		request["to"] = asked.value;
	}
	// The desktop's proof that the listener asked for this, without which a window may not come forward.
	const QString token = qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
	if (!token.isEmpty()) request["token"] = token;
	request["program"] = program_mark();
	QJsonObject answer;
	QString error;
	const Instance::Outcome outcome = instance.hand_over(request, &answer, &error);
	if (outcome == Instance::Outcome::Became) return -1;
	if (outcome == Instance::Outcome::Failed) {
		std::fprintf(stderr, "arietta: %s\n", qPrintable(error));
		return 1;
	}
	// For programs: the answer as it came (docs/control.md).
	if (asked.json) std::fputs((QJsonDocument(answer).toJson(QJsonDocument::Compact) + "\n").constData(), stdout);
	if (!answer.value("ok").toBool()) {
		std::fprintf(stderr, "arietta: %s\n", qPrintable(answer.value("error").toString()));
		return 1;
	}
	if (asked.command == QLatin1String("what") && !asked.json) std::fputs(qPrintable(describe_what(answer)), stdout);
	if (asked.command == QLatin1String("queue") && !asked.json) std::fputs(qPrintable(describe_queue(answer)), stdout);
	if (answer.value("other").toBool() && asked.command != QLatin1String("quit"))
		std::fprintf(stderr, "arietta: the Arietta that runs is an older one than this (it was started before this one was built or installed). Quit it and start again to use this one.\n");
	return 0;
}

}  // namespace

#ifdef _WIN32
// Arietta is a program with a window on Windows, so it has no console of its own. Started from
// one (arietta --what, arietta --help), it writes into the console it was started from, unless
// what it writes is sent elsewhere already.
void use_the_console_started_from() {
	const auto unset = [](DWORD which) {
		const HANDLE h = GetStdHandle(which);
		return h == nullptr || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN;
	};
	const bool out = unset(STD_OUTPUT_HANDLE), err = unset(STD_ERROR_HANDLE);
	if (out || err) {
		if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;      // started from Explorer: --help is a message box
		if (out && std::freopen("CONOUT$", "w", stdout)) std::setvbuf(stdout, nullptr, _IONBF, 0);
		if (err && std::freopen("CONOUT$", "w", stderr)) std::setvbuf(stderr, nullptr, _IONBF, 0);
	}
	// There is somewhere to write to: Qt's help and complaints about the command line go there,
	// in UTF-8 as the rest (a track's name in an answer to --what).
	arietta::cli::prepare_console();
	qputenv("QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES", "1");
}
#endif

// The listener's settings in the state file ("settings"), for what must be known before there is
// a session: the text size (before the application object: Qt takes its scale at its start) and
// the language (before anything makes words).
static QJsonObject kept_settings(const QString& state_file) {
	if (state_file.isEmpty()) return {};
	QFile file(state_file);
	if (!file.open(QIODevice::ReadOnly)) return {};
	return QJsonDocument::fromJson(file.read(1 << 22)).object().value(QStringLiteral("settings")).toObject();
}

// The text size: 1, 1.15, 1.3 or 1.5.
static double text_scale(const QJsonObject& settings) {
	return std::clamp(settings.value(QStringLiteral("textSize")).toDouble(1.0), 1.0, 2.0);
}

// How this start was begun, without what it was asked to do once (music to play, a command, a
// picture): what beginning afresh takes along.
static QStringList start_again_as(const QCommandLineParser& args, const QString& program) {
	QStringList again{program};
	for (const char* flag : {"silent", "dop", "no-mpris"})
		if (args.isSet(flag)) again << QStringLiteral("--%1").arg(QLatin1String(flag));
	for (const char* option : {"library", "target", "direct", "alsa", "state", "size"})
		if (args.isSet(option)) again << QStringLiteral("--%1=%2").arg(QLatin1String(option), args.value(option));
	return again;
}

// The program. `again`: filled if it is to be begun afresh when everything of this run has been
// let go of (Desktop::startAgain).
static int run(int argc, char** argv, QStringList& again) {
#ifdef _WIN32
	use_the_console_started_from();
#endif
	// What was asked is read before there is an application: a start that only hands something
	// to the Arietta that runs needs no screen, and must not become a second player meanwhile.
	QStringList given;
	for (int i = 0; i < argc; ++i) given.push_back(QString::fromLocal8Bit(argv[i]));
	QCommandLineParser args;
	args.setApplicationDescription(QStringLiteral("Arietta, a music player. Started while it runs, it hands the files to the one that runs, or tells it what to do."));
	args.addHelpOption();
	args.addVersionOption();
	args.addPositionalArgument(QStringLiteral("files"), QStringLiteral("Music to play now: files, folders, playlist files, cue sheets."), QStringLiteral("[FILE...]"));
	args.addOptions({{"queue", "Put the files at the end of the queue instead of playing them now."},
	                 {"queue-next", "Put the files behind what is being heard."},
	                 {"together", "One of several files opened at the same moment by a file manager that starts the program once for each: those that come within half a second are taken as one, in the order of their names."},
	                 {"play-pause", "Play, or pause: as the key does."},
	                 {"play", "Play (go on where the listener was)."},
	                 {"pause", "Pause."},
	                 {"stop", "Stop."},
	                 {"next", "The next track."},
	                 {"previous", "The track before, or this one from its beginning."},
	                 {"show", "Bring the window to the front."},
	                 {"what", "Print what plays."},
	                 {"list-queue", "Print the queue."},
	                 {"seek", "Jump: +10 or -10 seconds from where it is, or to a place: 83, 1:23, 1:02:03.", "place"},
	                 {"volume", "Louder or quieter: up, down (3 dB), mute (and back), or a level in dB: 0 (full), -12.", "volume"},
	                 {"rate", "Rate what plays: 0 (no rating) to 5 marks.", "marks"},
	                 {"speed", "The speed of what plays (music or talk): faster, slower, as-recorded (and back), or 0.25 to 4.", "speed"},
	                 {"shuffle", "Shuffle: off, tracks, albums.", "how"},
	                 {"repeat", "Repeat: off, queue, track.", "how"},
	                 {"play-entry", "Play this entry of the queue (1 is the first, as --list-queue numbers them).", "place"},
	                 {"remove", "Take this entry out of the queue.", "place"},
	                 {"move", "Move an entry of the queue: FROM,TO (3,1 makes the third the first).", "places"},
	                 {"clear-queue", "Empty the queue (the music stops)."},
	                 {"json", "With a command: print the answer of the Arietta that runs as JSON, for programs."},
	                 {"quit", "End the Arietta that runs."},
	                 {"library", "The library file, if it is not the usual one.", "file"},
	                 {"target", "An output of the sound system to play to (as arietta-play --outputs lists them).", "output"},
	                 {"direct", "Play straight to a device instead, exclusively (an ALSA device on Linux, WASAPI's exclusive way on Windows).", "device"},
	                 {"alsa", "The same as --direct.", "device"},
	                 {"silent", "Play into nothing: no sound is made."},
	                 {"dop", "The DAC understands DSD over PCM."},
	                 {"shot", "Draw the window into a PNG file and leave.", "file"},
	                 {"shot-after", "With --shot: take the picture after this many seconds.", "seconds"},
	                 {"page", "With --shot: the page to show.", "name"},
	                 {"play-album", "Start this album of the library at once.", "number"},
	                 {"size", "The size of the window, as WIDTHxHEIGHT.", "size"},
	                 {"state", "Where the queue is kept between starts.", "file"},
	                 {"no-mpris", "Do not appear to the desktop as a media player."},
	                 {"quit-after", "Leave after this many seconds.", "seconds"},
	                 {"drop", "For tests: drop this file or folder on the window a second after the start.", "path"}});
	// What is not understood here may be an option of Qt's own ("-platform"), which only the
	// application object knows how to take away: that case is settled further down.
	const bool understood = args.parse(given);
	if (understood && (args.isSet("help") || args.isSet("help-all") || args.isSet("version"))) {
		QCoreApplication teller(argc, argv);
		QCoreApplication::setApplicationName(QStringLiteral("arietta"));
		QCoreApplication::setApplicationVersion(QString::fromStdString(arietta::arietta_version()));
		args.process(teller);          // says how the program is used, or which it is, and leaves
		return 0;
	}
	bool shot = false;
	for (int i = 1; i < argc; ++i) shot = shot || QByteArray(argv[i]) == "--shot" || QByteArray(argv[i]).startsWith("--shot=");

	Asked asked;
	QString state_file;
	std::unique_ptr<Profiles> profiles;
	std::unique_ptr<Instance> instance;
	enum class Next { BeTheApp, HandOver, Leave, LeaveFailed };
	// With the place taken (or no place to take): the app, or nothing to do here.
	const auto alone = [&]() -> Next {
		// Nothing runs. "Play" and "show" are reasons to start; the rest has nobody to tell.
		const bool starts = asked.command.isEmpty() || asked.command == QLatin1String("play") || asked.command == QLatin1String("play-pause") || asked.command == QLatin1String("show");
		if (!asked.paths.isEmpty() || starts) return Next::BeTheApp;
		if (asked.command == QLatin1String("quit")) return Next::Leave;
		std::fprintf(stderr, "arietta: Arietta is not running.\n");
		return Next::LeaveFailed;
	};
	// Who this start is: the app, or a messenger to the app that runs.
	const auto settle = [&]() -> Next {
		for (const QString& name : args.positionalArguments()) {
			// A file manager may hand over addresses ("file:///...") instead of names.
			const QString path = path_given(name);
			if (!path.isEmpty()) asked.paths.push_back(path);
		}
		asked.how = args.isSet("queue-next") ? 2 : args.isSet("queue") ? 1 : 0;
		asked.together = args.isSet("together");
		for (const char* command : {"play-pause", "play", "pause", "stop", "next", "previous", "show", "what", "quit"})
			if (asked.command.isEmpty() && args.isSet(command)) asked.command = QLatin1String(command);
		if (asked.command.isEmpty() && args.isSet("list-queue")) asked.command = QStringLiteral("queue");
		if (asked.command.isEmpty() && args.isSet("clear-queue")) asked.command = QStringLiteral("clear");
		asked.json = args.isSet("json");
		for (const char* command : {"seek", "volume", "rate", "speed", "shuffle", "repeat", "play-entry", "remove", "move"})
			if (asked.command.isEmpty() && args.isSet(command)) {
				asked.command = QLatin1String(command);
				asked.value = args.value(command);
			}
		// The queue of last time. A picture taken for looking at the app starts from nothing unless told otherwise.
		state_file = args.value("state");
		if (state_file.isEmpty() && !shot) {
			state_file = default_state_file();
#ifdef _WIN32
			// Where an Arietta before 0.2 kept its things on Windows (the folders of Linux).
			if (qEnvironmentVariableIsEmpty("XDG_STATE_HOME") && qEnvironmentVariableIsEmpty("XDG_CACHE_HOME"))
				std::fputs(qPrintable(bring_along_older_folders(QDir::homePath(), state_file, cache_folder())), stderr);
#endif
		}
		// One Arietta per file the queue is kept in. A picture taken in passing keeps none and is
		// nobody's player: it neither hands over nor is handed anything.
		const QString file = args.isSet("library") ? args.value("library") : QString::fromStdString(arietta::default_library_path(false));
		profiles = std::make_unique<Profiles>(file, state_file);
		state_file = profiles->state();
		if (state_file.isEmpty()) return Next::BeTheApp;
		instance = std::make_unique<Instance>(state_file);
		return instance->claim() ? alone() : Next::HandOver;
	};
	if (understood) {
		Next next = settle();
		if (next == Next::HandOver) {
			int ended;
			QString program;
			{
				QCoreApplication messenger(argc, argv);
				program = QCoreApplication::applicationFilePath();
				ended = hand_over(*instance, asked);
			}
			if (ended >= 0) return ended;
			// There was nobody behind the lock, and this start holds it now.
			next = alone();
			if (next == Next::BeTheApp) {
				// The app is made in a program of its own, begun afresh: this one has been a
				// messenger, and a program is one or the other.
				instance.reset();
				if (qEnvironmentVariableIsSet("ARIETTA_INSTANCE_DEBUG")) std::fprintf(stderr, "arietta: nobody was behind the lock: beginning afresh as the app\n");
#ifdef Q_OS_UNIX
				::execv(program.toLocal8Bit().constData(), argv);
#endif
				return QProcess::startDetached(program, given.mid(1)) ? 0 : 1;
			}
		}
		if (next != Next::BeTheApp) return next == Next::Leave ? 0 : 1;
	}

	// The look is the app's own; no desktop style is laid over it.
	QQuickStyle::setStyle(QStringLiteral("Basic"));
	if (shot && qEnvironmentVariableIsEmpty("ARIETTA_SHOT_CARD")) {
		// Without a screen: drawn by the processor into memory.
		qputenv("QT_QPA_PLATFORM", "offscreen");
		QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
	}
	// An application "with widgets", though the window has none: the desktop's own dialog for
	// choosing a folder is a widget on some desktops (KDE gives it to nobody else), and without
	// it Qt puts a stand-in of its own on the screen. The icon among the desktop's small ones
	// and its menu are widgets too.
	// The listener's text size (Settings): the whole window scaled, from the start after it was
	// chosen, unless the system or the listener's own environment scales it already.
	double text_size_in_use = 1.0;
	bool scaled_here = false;
	const bool scaled_by_system = !qEnvironmentVariableIsEmpty("QT_SCALE_FACTOR");
	if (!scaled_by_system) {
		text_size_in_use = text_scale(kept_settings(state_file));
		scaled_here = text_size_in_use > 1.0;
		if (scaled_here) qputenv("QT_SCALE_FACTOR", QByteArray::number(text_size_in_use, 'f', 2));
	}
	QApplication app(argc, argv);
	const QString started_as = program_mark();     // which program this is, for later starts to compare with
	// Qt has just switched the C library to the computer's own way of writing numbers. The engine
	// writes "44.1 kHz" and reads "12.5" from files, with a point, on every computer.
	std::setlocale(LC_NUMERIC, "C");
	QGuiApplication::setApplicationName(QStringLiteral("Arietta"));
	QGuiApplication::setApplicationDisplayName(QStringLiteral("Arietta"));
	QGuiApplication::setDesktopFileName(QStringLiteral(ARIETTA_APP_ID));
	QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/arietta/branding/icons/hicolor/scalable/apps/arietta.svg")));
	// Whether closing the window ends the program is the listener's choice (desktop.h): the
	// window says so itself when it is closed.
	QGuiApplication::setQuitOnLastWindowClosed(false);
	if (!understood) {
		// Read again without what Qt took for itself; if it still makes no sense, this says so and leaves.
		args.process(app);
		Next next = settle();
		if (next == Next::HandOver) {
			const int ended = hand_over(*instance, asked);
			if (ended >= 0) return ended;
			next = alone();                // nobody was behind the lock: this start is the app, or has nobody to tell
		}
		if (next != Next::BeTheApp) return next == Next::Leave ? 0 : 1;
	}

#ifdef Q_OS_UNIX
	quit_when_told(app);
#endif

	for (const QString& weight : load_typeface())
		std::fprintf(stderr, "arietta: the typeface Arietta Sans (%s) could not be loaded\n", qPrintable(weight));

	// An output named here is used for this run; otherwise the one chosen in the app last time.
	OutputChoice output;
	output.given = args.isSet("silent") || args.isSet("direct") || args.isSet("alsa") || args.isSet("target") || args.isSet("dop");
	output.dop = args.isSet("dop");
	if (args.isSet("silent")) {
		output.kind = QStringLiteral("none");
	} else if (args.isSet("direct") || args.isSet("alsa")) {
		output.kind = QString::fromStdString(arietta::route_kind(arietta::Route::Direct));
		output.id = args.value(args.isSet("direct") ? "direct" : "alsa");
	} else if (args.isSet("target")) {
		output.kind = QString::fromStdString(arietta::route_kind(arietta::Route::Shared));
		output.id = args.value("target");
	}

	// The window's language (languages.h): the listener's choice, else the system's. Before the
	// library and the session, which make words of their own as they start.
	Languages languages(kept_settings(state_file).value(QStringLiteral("language")).toString());

	std::unique_ptr<LibraryStore> library;
	try {
		if (!args.isSet("library")) arietta::default_library_path();
		library = std::make_unique<LibraryStore>(profiles->current(), nullptr, !shot);
	} catch (const std::exception& e) {
		std::fprintf(stderr, "arietta: %s\n", e.what());
		return 1;
	}
	Playback playback(library.get(), state_file, output);
	// Another language is kept. (The library and the session make their words again by themselves.)
	QObject::connect(&languages, &Languages::changed, &playback, [&playback](const QString& code) { playback.setSetting(QStringLiteral("language"), code); });
	// Small copies of the album pictures are kept between starts; a picture taken in passing leaves none.
	const QString cache = cache_folder();
	const QString copies = shot ? QString() : cache + QStringLiteral("/covers");
	playback.setCoverCopies(copies);
	if (shot) playback.sound()->setProperty("pace", "calm");      // (nobody is there to say whether the pictures may flash)
	playback.setLookForPlayers(!shot);             // players on the network are looked for when the outputs are listed
	Desktop desktop(&playback, !shot);

	// Looking albums up on the internet (lookup_client.h): only when the listener asks. A picture
	// of the app asks nobody: the addresses then lead nowhere, unless a test names its own
	// catalogue (ARIETTA_LOOKUP_URLS, "catalogue|covers": for tests and pictures only).
	Lookup lookup(library.get(), shot ? QDir::tempPath() + QStringLiteral("/arietta-looked-up") : cache + QStringLiteral("/looked-up"));
	// Arietta from a phone (off unless switched on; a picture of the app opens nothing on the
	// network). Made before the pages, like everything they use.
	// (For tests and pictures of the page: ARIETTA_REMOTE_HERE="PORT" or "PORT:FIGURES" makes it
	// answer at that port to this computer alone, with those figures to be let in by.)
	const QStringList remote_here = qEnvironmentVariable("ARIETTA_REMOTE_HERE").split(QLatin1Char(':'), Qt::SkipEmptyParts);
	Remote remote(&playback, library.get(), copies.isEmpty() ? QDir::tempPath() + QStringLiteral("/arietta-remote-covers") : copies,
	              remote_here.isEmpty() ? arietta::UpnpOutput::kPort : remote_here[0].toUShort(), !remote_here.isEmpty(), !shot || !remote_here.isEmpty());
	if (remote_here.size() > 1) remote.setFiguresForTests(remote_here[1]);
	const QStringList lookup_at = qEnvironmentVariable("ARIETTA_LOOKUP_URLS").split(QLatin1Char('|'));
	if (lookup_at.size() == 2) {
		lookup.setAddresses(lookup_at[0], lookup_at[1]);
		lookup.setPause(0);
	} else if (shot) {
		lookup.setAddresses(QStringLiteral("http://127.0.0.1:9"), QStringLiteral("http://127.0.0.1:9"));
	}

	// An audio CD in a drive (discs.h): its names are looked up as soon as it comes in, by the
	// disc's own name and table of contents. A picture of the app asks nobody and keeps nothing.
	Lookup disc_lookup(library.get(), shot ? QDir::tempPath() + QStringLiteral("/arietta-looked-up") : cache + QStringLiteral("/looked-up"));
	if (lookup_at.size() == 2) {
		disc_lookup.setAddresses(lookup_at[0], lookup_at[1]);
		disc_lookup.setPause(0);
	} else if (shot) {
		disc_lookup.setAddresses(QStringLiteral("http://127.0.0.1:9"), QStringLiteral("http://127.0.0.1:9"));
	}
	Discs discs(&playback, &disc_lookup, shot ? QString() : cache + QStringLiteral("/discs"), !shot || lookup_at.size() == 2);
	// The disc ripped (ripper.h): AccurateRip and the CUETools database asked only when the
	// listener rips. A picture of the app asks nobody.
	Ripper ripper(&discs, &playback, QString::fromStdString(arietta::drive_memory_path(library->file())), !shot);

	// What was listened to, to the listener's own ListenBrainz account (listenbrainz.h): nothing
	// until they give a token. A picture of the app sends nothing anywhere (it keeps no state, so
	// no token, and its address leads nowhere besides).
	ListenBrainz listenbrainz(&playback, library.get());
	if (shot) listenbrainz.setAddress(QStringLiteral("http://127.0.0.1:9"));
	// The same to Last.fm (lastfm.h), in a build that carries the project's key.
	LastFm lastfm(&playback, library.get());
	if (shot) lastfm.setAddresses(QStringLiteral("http://127.0.0.1:9/"), QStringLiteral("http://127.0.0.1:9/"));
	// Stations looked for in radio-browser.info's directory (station_finder.h): only when the
	// listener searches. A picture of the app asks nobody, unless a test names its own directory
	// (ARIETTA_RADIO_DIRECTORY: for tests and pictures only).
	StationFinder station_finder(library.get(), &playback);
	if (const QString directory = qEnvironmentVariable("ARIETTA_RADIO_DIRECTORY"); !directory.isEmpty()) station_finder.setAddress(directory);
	else if (shot) station_finder.setAddress(QStringLiteral("http://127.0.0.1:9"));
	// The words of a song looked up in LRCLIB (lyrics_lookup.h), when the listener asks. The same
	// for pictures (ARIETTA_LYRICS_URL: for tests and pictures only).
	LyricsLookup lyrics_lookup(&playback);
	if (const QString words = qEnvironmentVariable("ARIETTA_LYRICS_URL"); !words.isEmpty()) lyrics_lookup.setAddress(words);
	else if (shot) lyrics_lookup.setAddress(QStringLiteral("http://127.0.0.1:9"));
	// Equaliser profiles for headphones from the AutoEq project (headphone_lookup.h), when the
	// listener looks. The same for pictures (ARIETTA_AUTOEQ_URL: for tests and pictures only).
	HeadphoneLookup headphones(&playback, shot ? QString() : cache);
	if (const QString base = qEnvironmentVariable("ARIETTA_AUTOEQ_URL"); !base.isEmpty()) headphones.setAddress(base);
	else if (shot) headphones.setAddress(QStringLiteral("http://127.0.0.1:9"));

	// Servers of the listener's own (servers.h): asked only once the listener has added one, and
	// then only for what is shown and played. A picture of the app keeps no state, so knows none.
	Servers servers(&playback, shot ? QString() : cache + QStringLiteral("/server-pictures"));
	// A newer Arietta said (release_watch.h): asked only where the listener switched it on or
	// presses "Look now". A picture keeps no state, so it is off there, and its address leads nowhere.
	ReleaseWatch releases(&playback);
	if (shot) releases.setAddress(QStringLiteral("http://127.0.0.1:9"));
#ifdef ARIETTA_ASK_RELEASES
	// Nothing brings a newer one of this package (Windows, the .deb files of the releases): the first start asks
	// whether Arietta may look for one.
	releases.setMayAsk(!shot);
#endif
	// Which Arietta this is, for Settings' About part (about.h).
	About about(QString::fromStdString(library->file()), state_file, shot ? QString() : cache);

	// The session ends once the window is gone and before anybody goes who hears of plays (ListenBrainz,
	// Last.fm, the servers, made above): the track being heard as Arietta quits is said to them too.
	const auto ending = qScopeGuard([&playback] { playback.endSession(); });
	QQmlApplicationEngine engine;
	engine.addImageProvider(QStringLiteral("cover"), new CoverProvider(library->file(), copies));
	engine.rootContext()->setContextProperty(QStringLiteral("library"), library.get());
	profiles->attach(&playback);
	engine.rootContext()->setContextProperty(QStringLiteral("profiles"), profiles.get());
	engine.rootContext()->setContextProperty(QStringLiteral("playback"), &playback);
	engine.rootContext()->setContextProperty(QStringLiteral("desktop"), &desktop);
	engine.rootContext()->setContextProperty(QStringLiteral("lookup"), &lookup);
	engine.rootContext()->setContextProperty(QStringLiteral("discs"), &discs);
	engine.rootContext()->setContextProperty(QStringLiteral("ripper"), &ripper);
	engine.rootContext()->setContextProperty(QStringLiteral("remote"), &remote);
	engine.rootContext()->setContextProperty(QStringLiteral("listenbrainz"), &listenbrainz);
	engine.rootContext()->setContextProperty(QStringLiteral("lastfm"), &lastfm);
	engine.rootContext()->setContextProperty(QStringLiteral("stationFinder"), &station_finder);
	engine.rootContext()->setContextProperty(QStringLiteral("lyricsLookup"), &lyrics_lookup);
	engine.rootContext()->setContextProperty(QStringLiteral("headphones"), &headphones);
	engine.rootContext()->setContextProperty(QStringLiteral("servers"), &servers);
	engine.rootContext()->setContextProperty(QStringLiteral("releases"), &releases);
	engine.rootContext()->setContextProperty(QStringLiteral("about"), &about);
	engine.addImageProvider(QStringLiteral("server"), new ServerPictures(&servers));
	engine.rootContext()->setContextProperty(QStringLiteral("languages"), &languages);
	engine.rootContext()->setContextProperty(QStringLiteral("textSizeInUse"), text_size_in_use);
	engine.rootContext()->setContextProperty(QStringLiteral("textSizeBySystem"), scaled_by_system);
	languages.attach(&engine);
	// The window as it was left (window_place.h), unless a size is asked for; a picture taken in
	// passing is the size asked for or the first start's, wherever it is drawn.
	const QStringList size = args.value("size").split(QLatin1Char('x'));
	QList<QRect> screens;
	if (QScreen* primary = QGuiApplication::primaryScreen()) screens.push_back(primary->availableGeometry());
	for (QScreen* s : QGuiApplication::screens())
		if (s != QGuiApplication::primaryScreen()) screens.push_back(s->availableGeometry());
	const bool can_place = !QGuiApplication::platformName().startsWith(QLatin1String("wayland")) && !shot;
	WindowStart start = window_start(shot ? QVariantMap() : playback.setting(QStringLiteral("window")).toMap(), shot ? QList<QRect>() : screens, can_place);
	if (size.size() == 2 && size[0].toInt() > 0 && size[1].toInt() > 0) start = {QSize(size[0].toInt(), size[1].toInt()), std::nullopt, false};
	engine.rootContext()->setContextProperty(QStringLiteral("startWidth"), start.size.width());
	engine.rootContext()->setContextProperty(QStringLiteral("startHeight"), start.size.height());
	engine.rootContext()->setContextProperty(QStringLiteral("startPage"), args.value("page"));
	QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
	engine.loadFromModule("Arietta", "Main");
	if (engine.rootObjects().isEmpty()) return 1;

	auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
	// The mini player (MiniPlayer.qml), the other window: its own size and place, kept apart.
	auto* mini = window ? qobject_cast<QQuickWindow*>(window->property("miniPlayer").value<QObject*>()) : nullptr;
	// Shown here, once it is where it belongs (Main.qml leaves it unshown), or the mini player in
	// its place where Arietta was left in it (a picture of it: --page mini).
	if (window && start.at) window->setPosition(*start.at);
	desktop.setWindow(window, start.at.has_value(), start.maximized);
	if (mini) {
		const QSize least(mini->minimumWidth(), mini->minimumHeight());
		WindowStart small = window_start(shot ? QVariantMap() : playback.setting(QStringLiteral("miniWindow")).toMap(), shot ? QList<QRect>() : screens, can_place,
		                                 QSize(mini->width(), mini->height()), least);
		mini->resize(small.size);
		if (small.at) mini->setPosition(*small.at);
		desktop.setMiniWindow(mini, small.at.has_value());
	}
	desktop.start(shot ? std::optional<bool>(args.value("page") == QLatin1String("mini")) : std::nullopt);
	if (!shot)
		QObject::connect(&app, &QCoreApplication::aboutToQuit, &playback, [&playback, &desktop] {
			playback.setSetting(QStringLiteral("window"), desktop.windowKept());
			playback.setSetting(QStringLiteral("miniWindow"), desktop.miniKept());
		});
#if ARIETTA_HAVE_QTDBUS
	// Media keys and the desktop's media widget. Not for a picture taken in passing: that must
	// not show up on anybody's desktop as a player.
	if (!args.isSet("no-mpris") && !shot) {
		MprisRoot* program = nullptr;
		if (start_mpris(&app, &playback, &program) && program) QObject::connect(program, &MprisRoot::raiseAsked, &desktop, [&desktop] { desktop.showWindow(); });
	}
#endif
	// Windows' media controls: the media keys, and what plays in the system's overlay. Not for a
	// picture, nor where it is asked not to appear as a media player.
	if (!args.isSet("no-mpris") && !shot && window) {
		auto* media = new SystemMedia(&playback, &app);
		media->setPanel(system_media_panel((quintptr)window->winId(), media));
	}
	// The computer stays awake while music plays (stay_awake.h); the same exceptions.
	std::unique_ptr<StayAwake> awake;
	if (!args.isSet("no-mpris") && !shot) awake = std::make_unique<StayAwake>(&playback, system_awake_hold());
	// From here on, later starts find this one.
	if (instance) {
		const RemoteDoors doors{[&desktop](const QString& token) { desktop.showWindow(token); }, [] { QCoreApplication::quit(); }, started_as};
		if (!instance->serve([&playback, doors](const QJsonObject& request) { return carry_out(playback, request, doors); }))
			std::fprintf(stderr, "arietta: later starts of Arietta will not find this one (no socket could be made for them)\n");
	}
	// Folders are watched and looked through at the start; not for a picture, which shows what the library holds.
	if (!shot) library->watchFolders();
	if (args.isSet("quit-after")) QTimer::singleShot((int)(args.value("quit-after").toDouble() * 1000), &app, [] { QCoreApplication::quit(); });
	if (args.isSet("play-album")) playback.playAlbum(args.value("play-album").toLongLong());
	if (!asked.paths.isEmpty()) {
		if (asked.together) playback.openTogether(asked.paths, asked.how);
		else playback.openPaths(asked.paths, asked.how);
	}
	else if (asked.command == QLatin1String("play") || asked.command == QLatin1String("play-pause")) playback.togglePause();
	if (args.isSet("drop") && window) {
		// The events a desktop sends when something is dragged over the window and let go.
		QTimer::singleShot(1000, window, [window, path = QFileInfo(args.value("drop")).absoluteFilePath()] {
			QMimeData carried;
			carried.setUrls({QUrl::fromLocalFile(path)});
			// The drag events take a QPointF from Qt 6.12 on (and call the QPoint ones old), a QPoint before.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
			const QPointF at(window->width() / 2.0, window->height() / 2.0);
#else
			const QPoint at(window->width() / 2, window->height() / 2);
#endif
			QDragEnterEvent enter(at, Qt::CopyAction, &carried, Qt::LeftButton, Qt::NoModifier);
			QCoreApplication::sendEvent(window, &enter);
			QDragMoveEvent move(at, Qt::CopyAction, &carried, Qt::LeftButton, Qt::NoModifier);
			QCoreApplication::sendEvent(window, &move);
			QDropEvent drop(QPointF(at), Qt::CopyAction, &carried, Qt::LeftButton, Qt::NoModifier);
			QCoreApplication::sendEvent(window, &drop);
		});
	}
	if (shot) {
		// A moment for pictures to load and for the music to get going, then the picture is taken.
		const int after = args.isSet("shot-after") ? std::max(1, (int)(args.value("shot-after").toDouble() * 1000))
		                  : args.isSet("play-album") || !asked.paths.isEmpty() || args.value("page").endsWith(QStringLiteral(":lookup")) ? 3500 : 1500;
		QTimer::singleShot(after, &app, [&] {
			QQuickWindow* shown = desktop.shownWindow();
			const bool saved = shown && shown->grabWindow().save(args.value("shot"));
			if (!saved) std::fprintf(stderr, "arietta: the picture could not be written to %s\n", qPrintable(args.value("shot")));
			QCoreApplication::exit(saved ? 0 : 1);
		});
	}
	const int ended = QGuiApplication::exec();
	// Later starts find this one no more: they wait until it has gone. (It may go round in a loop of
	// events once more, for a server to take the last play: servers.cpp. A file opened then would be lost.)
	if (instance) instance->stopServing();
	if (desktop.startsAgain()) {
		again = start_again_as(args, QCoreApplication::applicationFilePath());
		// The fresh start reads the text size anew: the scale this run set for itself does not go along.
		if (scaled_here) qunsetenv("QT_SCALE_FACTOR");
	}
	return ended;
}

int main(int argc, char** argv) {
	QStringList again;
	const int ended = run(argc, argv, again);
	if (again.isEmpty()) return ended;
	// Begun afresh, as asked: the window, the session and the lock of the first run are gone by now,
	// and the queue is written.
#ifdef Q_OS_UNIX
	std::vector<QByteArray> held;
	for (const QString& part : again) held.push_back(part.toLocal8Bit());
	std::vector<char*> parts;
	for (QByteArray& part : held) parts.push_back(part.data());
	parts.push_back(nullptr);
	::execv(parts[0], parts.data());
	std::fprintf(stderr, "arietta: could not begin afresh: %s\n", std::strerror(errno));
	return 1;
#else
	return QProcess::startDetached(again[0], again.mid(1)) ? 0 : 1;
#endif
}
