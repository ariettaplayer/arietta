// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The window itself, as the program shows it: loaded here with everything its pages use, its
// keys pressed as a keyboard would press them, and what a screen reader would be told read back.
// Nothing here makes sound (the output is none) or goes on the network (every address leads
// nowhere), and no drive is looked at.
#include "app/profiles.h"
#include <gtest/gtest.h>

#include <fstream>

#include <QAccessible>
#include <QClipboard>
#include <QGuiApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QCoreApplication>
#include <QXmlStreamReader>
#include <map>
#include <set>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTest>
#include <QTimer>
#include <QElapsedTimer>
#include <QtQml/qqmlextensionplugin.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>

#include "app/desktop.h"
#include "app/sound_art.h"
#include "app/stereo_art.h"
#include "app/window_place.h"
#include "app/discs.h"
#include "app/ripper.h"
#include "cd_test_image.h"
#include "app/languages.h"
#include "app/library_store.h"
#include "app/lastfm.h"
#include "app/listenbrainz.h"
#include "app/lookup_client.h"
#include "app/lyrics_lookup.h"
#include "app/headphone_lookup.h"
#include "app/about.h"
#include "engine/version.h"
#include "app/release_watch.h"
#include "app/playback.h"
#include "app/remote.h"
#include "app/station_finder.h"
#include "app/servers.h"
#include "fake_catalogue.h"
#include "engine/upnp_output.h"
#include "library/library.h"
#include "library/scanner.h"
#include "test_files.h"

Q_IMPORT_QML_PLUGIN(AriettaPlugin)

namespace fs = std::filesystem;

namespace {

// A library of two albums, three silent tracks in all.
struct Music {
	fs::path dir;
	QString db;
	explicit Music(const std::string& name) {
		dir = test_files::temp_dir() / name;
		fs::remove_all(dir);
		put("Key Band - Key Album (2020)/01 - First.wav", 1.5);
		put("Key Band - Key Album (2020)/02 - Second.wav", 1.0);
		put("Other Band - Other Album (2021)/01 - Only.wav", 1.0);
		db = QString::fromStdString((dir / "library.db").generic_string());
		arietta::Library library(db.toStdString());
		library.add_root((dir / "music").generic_string());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		// A composer, for the composers' list and a composer's page (classical music).
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Key Album") library.correct(library.album_tracks(a.id).front().id, "composer", "Key Composer");
		arietta::scan(library, options);
	}
	void put(const std::string& inside, double seconds) {
		const fs::path path = dir / "music" / inside;
		fs::create_directories(path.parent_path());
		const test_files::Bytes pcm((size_t)(seconds * 8000) * 2, 0);
		const test_files::Bytes wav = test_files::wav(1, 8000, 16, pcm);
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
	}
};

OutputChoice none() {
	OutputChoice o;
	o.kind = QStringLiteral("none");
	o.given = true;
	return o;
}

QString role_word(QAccessible::Role role) {
	switch (role) {
	case QAccessible::Button: return QStringLiteral("button");
	case QAccessible::PageTab: return QStringLiteral("page");
	case QAccessible::List: return QStringLiteral("list");
	case QAccessible::ListItem: return QStringLiteral("row");
	case QAccessible::EditableText: return QStringLiteral("field");
	case QAccessible::Slider: return QStringLiteral("slider");
	case QAccessible::ComboBox: return QStringLiteral("choice");
	case QAccessible::ColumnHeader: return QStringLiteral("heading");
	case QAccessible::CheckBox: return QStringLiteral("switch");
	case QAccessible::MenuItem: return QStringLiteral("menu item");
	case QAccessible::PopupMenu: return QStringLiteral("menu");
	default: return QStringLiteral("role %1").arg((int)role);
	}
}

// What can be pressed, set or typed into, and so must say what it is.
bool must_be_named(QAccessible::Role role) {
	switch (role) {
	case QAccessible::Button: case QAccessible::PageTab: case QAccessible::ListItem: case QAccessible::EditableText:
	case QAccessible::Slider: case QAccessible::ComboBox: case QAccessible::ColumnHeader: case QAccessible::CheckBox:
	case QAccessible::MenuItem: case QAccessible::RadioButton:
		return true;
	default:
		return false;
	}
}

// The window with the objects the program gives it, as for a picture taken in passing (main.cpp).
struct Window {
	LibraryStore library;
	Playback playback;
	Desktop desktop;
	Lookup lookup, disc_lookup;
	Remote remote;
	Discs discs;
	Ripper ripper;                         // asks no database (as main.cpp makes it for a picture)
	ListenBrainz listenbrainz;
	LastFm lastfm;
	StationFinder station_finder;
	LyricsLookup lyrics_lookup;
	HeadphoneLookup headphones;
	Servers servers;
	ReleaseWatch releases;
	About about;
	Languages languages{QStringLiteral("en")};      // English whatever the computer's own language
	QQmlApplicationEngine engine;
	QQuickWindow* window = nullptr;
	QQuickWindow* mini = nullptr;          // the mini player (MiniPlayer.qml)
	QQuickWindow* keys_to = nullptr;       // the window the keys go to and that is looked at, if not `window`
	QStringList complaints;

	// `as_left`: the window that was shown when Arietta was left, as the program starts (main.cpp).
	// `ask_releases`: the window asks whether to look for new releases, as on Windows (main.cpp).
	Window(const Music& music, const QString& page, bool as_left = false, bool ask_releases = false)
	    : library(music.db), playback(&library, QString::fromStdString((music.dir / "state.json").generic_string()), none()),
	      desktop(&playback, false),
	      lookup(&library, QDir::tempPath() + QStringLiteral("/arietta-window-looked-up")),
	      disc_lookup(&library, QDir::tempPath() + QStringLiteral("/arietta-window-looked-up")),
	      remote(&playback, &library, QDir::tempPath() + QStringLiteral("/arietta-window-remote"), arietta::UpnpOutput::kPort, false, false),
	      discs(&playback, &disc_lookup, QString(), false),
	      ripper(&discs, &playback, QString::fromStdString((music.dir / "drives.txt").generic_string()), false), listenbrainz(&playback, &library), lastfm(&playback, &library),
	      station_finder(&library, &playback),
	      lyrics_lookup(&playback), headphones(&playback, QString()), servers(&playback, QString()), releases(&playback),
	      about(music.db, QString::fromStdString((music.dir / "state.json").generic_string()), QString()) {
		const QString nowhere = QStringLiteral("http://127.0.0.1:9");
		lookup.setAddresses(nowhere, nowhere);
		disc_lookup.setAddresses(nowhere, nowhere);
		listenbrainz.setAddress(nowhere);
		lastfm.setKey(QStringLiteral("0123456789abcdef0123456789abcdef"), QStringLiteral("fedcba9876543210fedcba9876543210"));
		lastfm.setAddresses(nowhere, nowhere);
		station_finder.setAddress(nowhere);
		lyrics_lookup.setAddress(nowhere);
		headphones.setAddress(nowhere);
		releases.setAddress(nowhere);
		releases.setMayAsk(ask_releases);
		QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError>& warnings) {
			for (const QQmlError& w : warnings) complaints << w.toString();
		});
		QQmlContext* c = engine.rootContext();
		c->setContextProperty(QStringLiteral("library"), &library);
		auto* profiles = new Profiles(music.db, QString::fromStdString((music.dir / "state.json").generic_string()), &playback);
		profiles->attach(&playback);
		c->setContextProperty(QStringLiteral("profiles"), profiles);
		c->setContextProperty(QStringLiteral("playback"), &playback);
		c->setContextProperty(QStringLiteral("desktop"), &desktop);
		c->setContextProperty(QStringLiteral("lookup"), &lookup);
		c->setContextProperty(QStringLiteral("discs"), &discs);
		c->setContextProperty(QStringLiteral("ripper"), &ripper);
		c->setContextProperty(QStringLiteral("remote"), &remote);
		c->setContextProperty(QStringLiteral("listenbrainz"), &listenbrainz);
		c->setContextProperty(QStringLiteral("lastfm"), &lastfm);
		c->setContextProperty(QStringLiteral("stationFinder"), &station_finder);
		c->setContextProperty(QStringLiteral("lyricsLookup"), &lyrics_lookup);
		c->setContextProperty(QStringLiteral("headphones"), &headphones);
		c->setContextProperty(QStringLiteral("servers"), &servers);
		c->setContextProperty(QStringLiteral("releases"), &releases);
		c->setContextProperty(QStringLiteral("about"), &about);
		engine.addImageProvider(QStringLiteral("server"), new ServerPictures(&servers));
		c->setContextProperty(QStringLiteral("languages"), &languages);
		c->setContextProperty(QStringLiteral("textSizeInUse"), 1.0);
		c->setContextProperty(QStringLiteral("textSizeBySystem"), false);
		languages.attach(&engine);
		c->setContextProperty(QStringLiteral("startWidth"), 1280);
		c->setContextProperty(QStringLiteral("startHeight"), 800);
		c->setContextProperty(QStringLiteral("startPage"), page);
		engine.loadFromModule("Arietta", "Main");
		if (!engine.rootObjects().isEmpty()) window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
		if (window) {
			// The two windows given to the desktop object as main.cpp gives them.
			mini = qobject_cast<QQuickWindow*>(window->property("miniPlayer").value<QObject*>());
			desktop.setWindow(window);
			desktop.setMiniWindow(mini);
			if (as_left) desktop.start();
			else window->show();
			QQuickWindow* shown = desktop.shownWindow();
			shown->requestActivate();
			(void)QTest::qWaitForWindowActive(shown);
			if (shown != window) keys_to = shown;
		}
		settle();
	}

	QQuickWindow* target() const { return keys_to ? keys_to : window; }

	// Long enough for lists to fill and pages to change.
	void settle(int ms = 150) { QTest::qWait(ms); }

	void press(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
		QTest::keyClick(target(), (Qt::Key)key, modifiers);
		settle(60);
	}

	QString heading() const { return window ? window->property("heading").toString() : QString(); }

	// What the keys are on, as a screen reader would say it: "button: Play".
	QString focus() const {
		QQuickWindow* in = target();
		QQuickItem* item = in ? in->activeFocusItem() : nullptr;
		// (Nothing: the window's own items, which Escape gives the keys to.)
		if (!item || item == in->contentItem() || item == in->property("contentItem").value<QQuickItem*>() || item->objectName() == QStringLiteral("keysAway"))
			return QStringLiteral("(nothing)");
		QAccessibleInterface* a = QAccessible::queryAccessibleInterface(item);
		if (!a || !a->isValid()) return QStringLiteral("(%1, not accessible)").arg(QString::fromUtf8(item->metaObject()->className()));
		return role_word(a->role()) + QStringLiteral(": ") + a->text(QAccessible::Name);
	}

	// Tab (or Shift+Tab) until `wanted` holds of what the keys are on; false after `most` presses.
	bool tab_to(const std::function<bool(const QString&)>& wanted, bool back = false, int most = 60) {
		for (int i = 0; i < most; ++i) {
			if (wanted(focus())) return true;
			press(Qt::Key_Tab, back ? Qt::ShiftModifier : Qt::NoModifier);
		}
		return wanted(focus());
	}
	bool tab_to(const QString& exactly, bool back = false) { return tab_to([&](const QString& f) { return f == exactly; }, back); }

	// Everything shown that can be pressed, set or typed into, and does not say what it is.
	QStringList unnamed() const {
		QStringList found;
		std::function<void(QAccessibleInterface*, int)> walk = [&](QAccessibleInterface* node, int depth) {
			if (!node || !node->isValid() || depth > 80) return;
			if (node->state().invisible) return;
			if (must_be_named(node->role()) && node->text(QAccessible::Name).trimmed().isEmpty()) {
				QObject* o = node->object();
				QQmlContext* where = o ? qmlContext(o) : nullptr;
				const QRect r = node->rect();
				found << QStringLiteral("%1 in %2 at %3,%4 (%5x%6)").arg(role_word(node->role()), where ? where->baseUrl().fileName() : QStringLiteral("?"))
				             .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
			}
			for (int i = 0; i < node->childCount(); ++i) walk(node->child(i), depth + 1);
		};
		walk(QAccessible::queryAccessibleInterface(target()), 0);
		return found;
	}
};

QString joined(const QStringList& l) { return l.join(QStringLiteral("\n  ")); }

}  // namespace

// Every page loads without a complaint from QML, and everything on it that can be pressed, set
// or typed into says what it is to a screen reader.
TEST(Window, EveryPageSaysWhatCanBeDoneOnIt) {
	Music music("window-pages");
	qputenv("ARIETTA_CD_DRIVES", "");
	// A server of one's own (servers.h), kept, with an album, an artist and a song.
	FakeCatalogue server;
	server.answer = [](const QString& path) -> std::pair<int, QByteArray> {
		const QByteArray album = R"({"id": "al-1", "name": "Server Album", "artist": "Server Band", "year": 2021, "songCount": 1, "coverArt": "co-1"})";
		const QByteArray songs = R"([{"id": "so-1", "title": "Server Song", "artist": "Server Band", "album": "Server Album", "albumId": "al-1", "track": 1, "duration": 61, "suffix": "flac"}])";
		const QByteArray artists = R"([{"id": "ar-1", "name": "Server Band", "albumCount": 1}])";
		QByteArray more;
		if (path.startsWith("/rest/getAlbumList2.view")) more = R"("albumList2": {"album": [)" + album + "]}";
		else if (path.startsWith("/rest/getAlbum.view")) more = R"("album": {"id": "al-1", "name": "Server Album", "artist": "Server Band", "song": )" + songs + "}";
		else if (path.startsWith("/rest/getArtists.view")) more = R"("artists": {"index": [{"name": "S", "artist": )" + artists + "}]}";
		else if (path.startsWith("/rest/search3.view")) more = R"("searchResult3": {"artist": )" + artists + R"(, "album": [)" + album + R"(], "song": )" + songs + "}";
		else if (path.startsWith("/rest/getCoverArt.view")) return {200, a_picture(32)};
		return {200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1")" + (more.isEmpty() ? QByteArray() : ", " + more) + "}}"};
	};
	{
		QFile state(QString::fromStdString((music.dir / "state.json").generic_string()));
		ASSERT_TRUE(state.open(QIODevice::WriteOnly));
		state.write(R"({"version": 1, "settings": {"servers": [{"key": "k1", "name": "Home server", "address": ")" + server.address().toLatin1() +
		            R"(", "user": "me", "salt": "s", "token": "t"}]}})");
	}
	for (const char* page : {"home", "now", "albums", "tracks", "artists", "playlists", "server", "server:artists", "server:album:al-1", "server:search:song", "radio", "folders", "queue", "listening", "settings:general", "settings:library", "settings:output", "settings:sound", "settings:about", "album:1", "eq", "report", "rule", "composers", "composer", "tracks:chosen", "convert:album:1"}) {
		QString name = QString::fromLatin1(page);
		if (name == "composer") {
			// The page of the one composer there is, by its number.
			arietta::Library library(music.db.toStdString());
			name += ":" + QString::number(library.people(arietta::Role::Composer).at(0).id);
		}
		Window w(music, name);
		ASSERT_NE(w.window, nullptr) << page << ":\n  " << joined(w.complaints).toStdString();
		w.settle(400);
		EXPECT_TRUE(w.complaints.isEmpty()) << page << ":\n  " << joined(w.complaints).toStdString();
		const QStringList unnamed = w.unnamed();
		EXPECT_TRUE(unnamed.isEmpty()) << page << ", without a name:\n  " << joined(unnamed).toStdString();
	}
}

// The chooser of "into a playlist" offers only playlists that can be added to: one found in the
// music folders is changed by its file alone, and adding to it did nothing while the chooser
// closed as if it had worked (as it leaves out one that keeps itself by its rule).
TEST(Window, ThePlaylistChooserOffersOnlyWhatCanBeAddedTo) {
	Music music("window-chooser");
	{
		const fs::path list = music.dir / "music" / "Mixes" / "Road Mix.m3u";
		fs::create_directories(list.parent_path());
		std::FILE* f = std::fopen(list.generic_string().c_str(), "wb");
		const std::string text = "../Key Band - Key Album (2020)/01 - First.wav\n../Other Band - Other Album (2021)/01 - Only.wav\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
		arietta::Library library(music.db.toStdString());
		library.add_playlist("Mine");
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		bool found = false;
		for (const arietta::PlaylistRow& p : library.playlists()) found = found || (p.found && p.name == "Road Mix");
		ASSERT_TRUE(found);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* chooser = w.window->findChild<QObject*>(QStringLiteral("playlistChooser"));
	ASSERT_NE(chooser, nullptr);
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "ask", Q_ARG(QVariant, QVariantList{}), Q_ARG(QVariant, QVariant(1)), Q_ARG(QVariant, false)));
	w.settle(300);
	QStringList names;
	std::function<void(QAccessibleInterface*, int)> walk = [&](QAccessibleInterface* node, int depth) {
		if (!node || !node->isValid() || depth > 80 || node->state().invisible) return;
		names << node->text(QAccessible::Name);
		for (int i = 0; i < node->childCount(); ++i) walk(node->child(i), depth + 1);
	};
	walk(QAccessible::queryAccessibleInterface(w.target()), 0);
	EXPECT_TRUE(names.contains(QStringLiteral("Into Mine"))) << joined(names).toStdString();
	EXPECT_FALSE(names.contains(QStringLiteral("Into Road Mix"))) << joined(names).toStdString();
}

// A rule written and not kept is asked about before its page is left, as the equaliser's changes
// and a CD's names are: the page said nothing, and what was typed was gone. Where it cannot be kept
// (no rule, or a new playlist without its name), "Keep" stays on the page, which says why.
TEST(Window, ARuleNotKeptIsAskedAboutBeforeItsPageIsLeft) {
	Music music("window-rule-unkept");
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		// As "Keep as a playlist" opens it: a rule, and no name yet.
		Window w(music, QStringLiteral("rule:unplayed"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.settle(300);
		QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
		ASSERT_NE(question, nullptr);
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
		w.settle(200);
		EXPECT_TRUE(question->property("opened").toBool());
		EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("playlists")) << "left without a word";
		// Kept without a name: it stays, and the name is asked for there.
		ASSERT_TRUE(QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, true)));
		w.settle(200);
		EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("playlists"));
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
		w.settle(200);
		ASSERT_TRUE(QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, false)));
		w.settle(200);
		EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("albums"));
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
	{
		// Nothing typed: left as any page is.
		Window w(music, QStringLiteral("rule"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.settle(300);
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
		w.settle(200);
		EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("albums"));
	}
}

// A kept station is forgotten at the second asking, as a playlist is removed: its address may
// have come from the directory or a file no longer at hand, and its hours go with it. The first
// version forgot it at one click on a word beside "+ queue", or at its menu's entry.
TEST(Window, AStationIsForgottenOnlyAtTheSecondAsking) {
	Music music("window-forget-station");
	{
		arietta::Library library(music.db.toStdString());
		arietta::StationRow station;
		station.name = "Night Waves";
		station.url = "http://127.0.0.1:9/night";
		library.add_station(station);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("radio"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	ASSERT_EQ(w.library.stations()->rowCount(), 1);
	ASSERT_TRUE(w.tab_to(QStringLiteral("row: Night Waves"))) << w.focus().toStdString();
	const auto choose = [&](const QString& entry) {
		w.press(Qt::Key_Menu);
		for (int i = 0; i < 8 && w.focus() != QStringLiteral("menu item: ") + entry; ++i)
			w.press(Qt::Key_Down);
		EXPECT_EQ(w.focus(), QStringLiteral("menu item: ") + entry);
		w.press(Qt::Key_Return);
		w.settle(200);
	};
	choose(QStringLiteral("Forget the station"));
	EXPECT_EQ(w.library.stations()->rowCount(), 1) << "forgotten at the first asking";
	choose(QStringLiteral("Really forget it?"));
	EXPECT_EQ(w.library.stations()->rowCount(), 0);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A number typed into a filter's field counts when the field is left, as at Enter: it stayed
// shown while the filter kept its old value, which "Keep" then wrote, and the curve said otherwise.
TEST(Window, AFiltersNumberCountsWhenItsFieldIsLeft) {
	Music music("window-eq-field");
	qputenv("ARIETTA_CD_DRIVES", "");
	const fs::path profile = music.dir / "Phones ParametricEQ.txt";
	{
		std::FILE* f = std::fopen(profile.generic_string().c_str(), "wb");
		const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 1000 Hz Gain 2.0 dB Q 1.40\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	}
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.playback.importEq(QUrl::fromLocalFile(QString::fromStdString(profile.generic_string()))));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openEq"));
	w.settle(300);
	ASSERT_TRUE(w.tab_to(QStringLiteral("field: dB"))) << w.focus().toStdString();
	QQuickItem* field = w.window->activeFocusItem();
	ASSERT_NE(field, nullptr);
	w.press(Qt::Key_A, Qt::ControlModifier);
	for (const char c : std::string("-4"))
		QTest::keyClick(w.target(), c);
	w.press(Qt::Key_Tab);
	w.settle(200);
	EXPECT_EQ(w.playback.eqBands()->value(0, "gain").toDouble(), -4.0) << "left without Enter: not taken";
	EXPECT_EQ(field->property("text").toString(), QStringLiteral("-4.0"));
	EXPECT_TRUE(w.playback.eqUnkept());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Tab goes through the whole window and comes round, Shift+Tab the same way back, and on the
// way are the rail, the search, the albums, the keys of the player and the volume.
// The search in the window's head waits until the typing pauses (a quarter of a second), as the
// words above the lists do: a search of a large library takes up to a tenth of a second in the
// window's thread, and it asked at every letter (E3 of the audit of 2026-12-11).
// Opt in with ARIETTA_TEST_TYPING=1. The files are hard links to silent WAVs.
// Their sizes and timestamps match the index, so this times a real unchanged
// rescan without decoding the same short recording a hundred thousand times.
TEST(Window, TypingDuringALargeRescan) {
	if (!qEnvironmentVariableIsSet("ARIETTA_TEST_TYPING")) GTEST_SKIP();
	qputenv("ARIETTA_CD_DRIVES", "");
	Music music("typing-rescan");
	const fs::path root = music.dir / "music";
	{
		arietta::Library lib(music.db.toStdString());
		const auto id = lib.roots().at(0).id;
		lib.begin();
		for (int a = 0; a < 10000; ++a) {
			const auto artist = "Silver Band " + std::to_string(a / 5);
			const auto album = "Sunrise " + std::to_string(a);
			const auto folder = artist + "/" + album + "/";
			fs::create_directories(root / folder);
			const auto source = root / (a % 2 ? "Key Band - Key Album (2020)/01 - First.wav" : "Other Band - Other Album (2021)/01 - Only.wav");
			arietta::FileRecord f;
			f.size = fs::file_size(source);
			f.mtime = fs::last_write_time(source).time_since_epoch().count();
			arietta::TrackRecord track;
			track.tags.artists = track.tags.album_artists = {artist};
			track.tags.album = album;
			track.audio.format = "WAV";
			track.audio.seconds = a % 2 ? 1.5 : 1;
			for (int t = 1; t <= 10; ++t) {
				const auto path = folder + std::to_string(t) + ".wav";
				fs::create_hard_link(source, root / path);
				track.tags.track = t;
				track.tags.title = "Song " + std::to_string(t);
				f.tracks = {track};
				lib.store(id, path, f);
			}
			if (a % 500 == 499) {
				lib.finish_changes(-1);
				lib.commit();
				lib.begin();
			}
		}
		lib.finish_changes();
		lib.commit();
		ASSERT_EQ(lib.summary().tracks, 100003);
	}

	Window w(music, qEnvironmentVariableIsSet("ARIETTA_TEST_TYPING_TRACKS") ? QStringLiteral("tracks") : QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr);
	w.press(Qt::Key_F, Qt::ControlModifier);
	QElapsedTimer clock;
	clock.start();
	qint64 last = 0, longest = 0;
	QTimer pulse;
	pulse.setTimerType(Qt::PreciseTimer);
	QObject::connect(&pulse, &QTimer::timeout, &pulse, [&] {
		const auto now = clock.elapsed();
		longest = std::max(longest, now - last);
		last = now;
	});
	pulse.start(5);
	const std::string queries[] = {"s", "key", "zzzzqq"};
	const int rounds = std::clamp(qEnvironmentVariableIntValue("ARIETTA_TEST_TYPING"), 1, 100);
	for (int i = 0; i < rounds * 3; ++i) {
		const auto& words = queries[i % 3];
		w.library.rescan();
		QTest::keyClick(w.target(), Qt::Key_A, Qt::ControlModifier);
		qint64 key = 0;
		for (const char c : words) {
			key = clock.elapsed();
			QTest::keyClick(w.target(), c);
		}
		const int wanted = words == "s" ? 60 : words == "key" ? 2 : 0;
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == wanted; }, 10000));
		const auto delay = clock.elapsed() - key;
		ASSERT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning(); }, 30000));
		QTest::qWait(100);
		std::printf("  %s: %lld ms to results, longest event interval %lld ms, %s\n", words.c_str(), (long long)delay,
		            (long long)longest, qPrintable(w.library.scanText()));
		std::fflush(stdout);
		ASSERT_TRUE(w.library.scanText().contains(QStringLiteral("100003 files"))) << qPrintable(w.library.scanText());
		longest = 0;
	}
}

TEST(Window, TheSearchWaitsUntilTheTypingPauses) {
	Music music("window-search-wait");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	w.press(Qt::Key_F, Qt::ControlModifier);
	const int before = w.library.searches();
	for (const char c : std::string("key"))
		QTest::keyClick(w.target(), c);
	EXPECT_EQ(w.library.searches(), before) << "a search while the words are typed";
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.library.searches() > before; }, 2000));
	QTest::qWait(400);
	EXPECT_EQ(w.library.searches(), before + 1);
	EXPECT_GT(w.library.foundAlbums()->count(), 0);
}

// A word that many artists have in their names: they keep to two lines until asked for, so that
// the albums and the tracks found are in view.
TEST(Window, ManyArtistsFoundLeaveRoomForTheRest) {
	Music music("window-search-crowd");
	for (int i = 10; i < 50; ++i) music.put("Crowded Orchestra " + std::to_string(i) + " - Album (2020)/01 - Song.wav", 0.1);
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("search:crowded"));
	ASSERT_NE(w.window, nullptr);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundArtists()->count() == 40; }, 3000));
	QTest::qWait(300);
	auto* artists = w.window->findChild<QQuickItem*>("foundArtists");
	ASSERT_NE(artists, nullptr);
	EXPECT_LE(artists->height(), 80);
	EXPECT_GE(artists->height(), 34);
	// What is in the window's view of the tracks and the albums.
	const auto room = [&](const QString& f) { return f.startsWith("row: ") && f.contains("Song"); };
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.contains("More artists"); })) << w.focus().toStdString();
	int buttons = 0;
	w.press(Qt::Key_Return);
	QTest::qWait(100);
	EXPECT_GT(artists->height(), 100);
	EXPECT_TRUE(w.focus().contains("Fewer artists")) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	QTest::qWait(100);
	EXPECT_LE(artists->height(), 80);
	// From the button the next stops are the albums and the tracks, not forty names.
	while (!room(w.focus()) && buttons++ < 6) w.press(Qt::Key_Tab);
	EXPECT_LT(buttons, 6) << w.focus().toStdString();
	QQuickItem* row = w.window->activeFocusItem();
	ASSERT_NE(row, nullptr);
	EXPECT_LT(row->mapToScene(QPointF(0, 0)).y(), w.window->height() - 150) << "the tracks are out of view";
}

TEST(Window, QueueFromSearchWithTheKeyboard) {
	Music music("window-search-queue");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr);
	w.playback.playAlbum(1);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.title() == "First"; }, 5000));
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	const double position = w.playback.position();
	auto* queue = w.playback.queue();
	ASSERT_EQ(queue->count(), 2);

	w.press(Qt::Key_F, Qt::ControlModifier);
	for (const char c : std::string("only")) QTest::keyClick(w.target(), c);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 1; }, 3000));
	const auto only = [](const QString& f) { return f.startsWith("row: ") && f.contains("Only"); };
	ASSERT_TRUE(w.tab_to(only)) << w.focus().toStdString();
	w.press(Qt::Key_Menu);
	w.press(Qt::Key_Down);
	ASSERT_EQ(w.focus(), "menu item: Play next");
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return queue->count() == 3; }, 3000));
	EXPECT_TRUE(only(w.focus()));
	EXPECT_EQ(queue->value(1, "title").toString(), "Only");
	EXPECT_EQ(queue->value(2, "title").toString(), "Second");

	// The old hit must no longer accept a click during the typing pause.
	QPointer<QQuickItem> old = w.window->activeFocusItem();
	w.press(Qt::Key_F, Qt::ControlModifier);
	w.press(Qt::Key_A, Qt::ControlModifier);
	for (const char c : std::string("key")) QTest::keyClick(w.target(), c);
	EXPECT_TRUE(!old || !old->isVisible() || !old->isEnabled());
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 2; }, 3000));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith("row: Key Album, Key Band"); }));
	w.press(Qt::Key_Menu);
	for (int i = 0; i < 3; ++i) w.press(Qt::Key_Down);
	ASSERT_EQ(w.focus(), "menu item: Add to the queue");
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return queue->count() == 5; }, 3000));
	EXPECT_EQ(queue->value(3, "title").toString(), "First");
	EXPECT_EQ(queue->value(4, "title").toString(), "Second");
	EXPECT_TRUE(w.playback.paused());
	EXPECT_EQ(w.playback.currentIndex(), 0);
	EXPECT_EQ(w.playback.title(), "First");
	EXPECT_DOUBLE_EQ(w.playback.position(), position);
}

TEST(Window, TabGoesThroughTheWholeWindow) {
	Music music("window-tab");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	EXPECT_EQ(w.focus(), QStringLiteral("(nothing)"));        // nothing has the keys at the start: the space bar plays
	QStringList forward;
	for (int i = 0; i < 80; ++i) {
		w.press(Qt::Key_Tab);
		const QString f = w.focus();
		if (!forward.isEmpty() && f == forward.first()) break;
		forward << f;
	}
	const QString seen = joined(forward);
	// (In a list the keys are on its current row, which a screen reader reads out.)
	for (const char* stop : {"page: Albums", "page: Settings", "field: Search", "row: Key Album, Key Band, 2020, WAV 16/8", "button: Play", "button: Next track", "slider: Volume"})
		EXPECT_TRUE(forward.contains(QString::fromLatin1(stop))) << stop << " was not reached; Tab went:\n  " << seen.toStdString();
	EXPECT_FALSE(forward.contains(QStringLiteral("(nothing)"))) << seen.toStdString();
	for (const QString& f : forward) EXPECT_FALSE(f.contains(QStringLiteral("not accessible"))) << seen.toStdString();
	// Back the same way.
	QStringList backward;
	for (int i = 0; i < forward.size(); ++i) {
		w.press(Qt::Key_Tab, Qt::ShiftModifier);
		backward.prepend(w.focus());
	}
	// (Tab went round once: the last press brought the keys back to the first stop.)
	EXPECT_EQ(joined(backward).toStdString(), joined(forward).toStdString());
}

TEST(Window, AnEmptyCoverLooksUpTheAlbumOnlyWhenAsked) {
	Music music("window-empty-cover");
	qputenv("ARIETTA_CD_DRIVES", "");
	FakeCatalogue catalogue;
	catalogue.answer = [](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?"))
			return {200, R"({"count":1,"releases":[{"id":"edition","title":"Key Album","score":100,"track-count":2,"artist-credit":[{"name":"Key Band"}]}]})"};
		if (path.startsWith("/ws/2/release/edition?"))
			return {200, R"({"id":"edition","title":"Different title","cover-art-archive":{"front":true},"media":[{"position":1,"tracks":[{"position":1,"title":"Different song"}]}]})"};
		if (path == "/caa/release/edition/front-1200") return {200, a_picture(32)};
		return {404, {}};
	};
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	w.lookup.setPause(10);
	QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, w.library.albums()->value(0, "albumId")));
	w.settle();
	ASSERT_EQ(w.heading(), "Key Album");
	const QString find = QStringLiteral("button: Find cover online");
	ASSERT_TRUE(w.tab_to(find));
	EXPECT_TRUE(catalogue.asked.isEmpty());
	QPointer<QQuickItem> cover = w.window->activeFocusItem();
	QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, cover->mapToScene(cover->boundingRect().center()).toPoint());
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.lookup.chosen().value("picture").toString().isEmpty(); }, 5000)) << w.lookup.said().toStdString();
	EXPECT_EQ(w.heading(), "Edit tags");
	EXPECT_TRUE(w.library.album().value("cover").toString().isEmpty());
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Take the picture")));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Keep")));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.heading() == "Key Album"; }, 5000));
	EXPECT_FALSE(w.library.album().value("cover").toString().isEmpty());
	EXPECT_EQ(w.library.albumTracks()->value(0, "title").toString(), "First");
	ASSERT_TRUE(cover);
	EXPECT_FALSE(cover->isVisible());
}

// Follow the row menu to an album, then its artist. Both links must
// leave Tab working on the visible page and Back must return to the row.
void albumAndArtistBack(Window& w) {
	w.press(Qt::Key_Menu);
	for (int i = 0; i < 8 && w.focus() != "menu item: Open the album"; ++i) w.press(Qt::Key_Down);
	ASSERT_EQ(w.focus(), "menu item: Open the album");
	w.press(Qt::Key_Return);
	ASSERT_EQ(w.heading(), "Key Album");
	QStringList stops;
	ASSERT_TRUE(w.tab_to([&](const QString& name) {
		stops << name;
		return name.endsWith("Open artist Key Band");
	})) << joined(stops).toStdString() << joined(w.complaints).toStdString();
	w.press(Qt::Key_Return);
	ASSERT_EQ(w.heading(), "Key Band");
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_EQ(w.heading(), "Key Album");
	w.press(Qt::Key_Left, Qt::AltModifier);
	w.settle();
}

void backToTrack(bool search) {
	qputenv("ARIETTA_CD_DRIVES", "");
	Music music(search ? "window-search-back" : "window-tracks-back");
	for (int i = 10; i < 58; ++i)
		music.put("Key Band - Key Album (2020)/" + std::to_string(i) + " - Excerpt " + std::to_string(i) + ".wav", 0.1);
	{
		arietta::Library lib(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	Window w(music, search ? QStringLiteral("albums") : QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr);
	QPointer<QQuickItem> field;
	if (search) {
		w.press(Qt::Key_F, Qt::ControlModifier);
		field = w.target()->activeFocusItem();
		for (char c : std::string("excerpt")) QTest::keyClick(w.target(), c);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 48; }, 3000));
	} else {
		w.library.setTracksView({{"words", "excerpt"}, {"sort", "title"}, {"down", true}});
		ASSERT_EQ(w.library.tracks()->count(), 48);
	}
	const auto view = w.library.tracksView();
	const auto heading = w.heading();
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("row: Excerpt"); })) << w.focus().toStdString();
	QPointer<QQuickItem> list = w.target()->activeFocusItem();
	while (list && !list->property("chosenCount").isValid()) list = list->parentItem();
	ASSERT_TRUE(list);
	w.press(Qt::Key_End);
	w.press(Qt::Key_PageUp);
	w.settle(400);
	const double top = list->property("contentY").toDouble();
	const int index = list->property("currentIndex").toInt();
	const QString row = w.focus();
	ASSERT_GT(top, 0);
	ASSERT_TRUE(w.target()->activeFocusItem()->property("picked").toBool());
	ASSERT_NO_FATAL_FAILURE(albumAndArtistBack(w));
	ASSERT_EQ(w.heading(), heading);
	ASSERT_TRUE(list);
	EXPECT_EQ(list->property("currentIndex").toInt(), index);
	EXPECT_NEAR(list->property("contentY").toDouble(), top, 1);
	ASSERT_EQ(w.focus().toStdString(), row.toStdString());
	EXPECT_TRUE(w.target()->activeFocusItem()->property("picked").toBool());
	if (search) {
		ASSERT_TRUE(field);
		EXPECT_EQ(field->property("text").toString(), "excerpt");
	} else EXPECT_EQ(w.library.tracksView(), view);
	w.press(Qt::Key_Down);
	EXPECT_EQ(list->property("currentIndex").toInt(), index + 1);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, BackToTheSameTracksRow) { backToTrack(false); }
TEST(Window, BackToTheSameSearchRow) { backToTrack(true); }

TEST(Window, BackToTheSameSearchAlbum) {
	Music music("window-search-album-back");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("search:band"));
	ASSERT_NE(w.window, nullptr);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundAlbums()->count() == 2; }, 3000));
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("row: Key Album, Key Band"); }));
	w.press(Qt::Key_Right);
	const QString tile = w.focus();
	ASSERT_TRUE(tile.startsWith("row: Other Album"));
	w.press(Qt::Key_Return);
	ASSERT_EQ(w.heading(), "Other Album");
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_EQ(w.heading(), "Search");
	ASSERT_EQ(w.focus().toStdString(), tile.toStdString());
	w.press(Qt::Key_Left);
	EXPECT_TRUE(w.focus().startsWith("row: Key Album"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, BackToTheSamePlaylistEntry) {
	Music music("window-playlist-back");
	qputenv("ARIETTA_CD_DRIVES", "");
	qint64 playlist;
	{
		arietta::Library lib(music.db.toStdString());
		playlist = lib.add_playlist("Long mix");
		const auto tracks = lib.album_tracks(lib.albums().front().id);
		ASSERT_EQ(tracks.size(), 2u);
		// The same recording can occur many times. Each occurrence has its own selection.
		std::vector<arietta::PlaylistAddition> entries(500);
		for (size_t i = 0; i < entries.size(); ++i) entries[i].track = tracks[i % 2].id;
		lib.add_to_playlist(playlist, entries);
	}
	Window w(music, QStringLiteral("playlist:%1").arg(playlist));
	ASSERT_NE(w.window, nullptr);
	ASSERT_EQ(w.heading(), "Long mix");
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("row: First"); })) << w.focus().toStdString();
	QPointer<QQuickItem> list = w.target()->activeFocusItem();
	while (list && !list->property("chosenCount").isValid()) list = list->parentItem();
	ASSERT_TRUE(list);
	w.press(Qt::Key_End);
	w.press(Qt::Key_PageUp);
	w.settle(400);
	const int index = list->property("currentIndex").toInt();
	const double top = list->property("contentY").toDouble();
	const QString row = w.focus();
	ASSERT_GT(index, 400);
	ASSERT_GT(top, 0);
	ASSERT_EQ(list->property("chosenCount").toInt(), 1);
	EXPECT_TRUE(w.target()->activeFocusItem()->property("picked").toBool());
	ASSERT_NO_FATAL_FAILURE(albumAndArtistBack(w));
	ASSERT_EQ(w.heading(), "Long mix");
	ASSERT_TRUE(list);
	EXPECT_EQ(list->property("currentIndex").toInt(), index);
	EXPECT_NEAR(list->property("contentY").toDouble(), top, 1);
	EXPECT_EQ(list->property("chosenCount").toInt(), 1);
	EXPECT_EQ(w.focus().toStdString(), row.toStdString());
	ASSERT_NE(w.target()->activeFocusItem(), nullptr);
	EXPECT_TRUE(w.target()->activeFocusItem()->property("picked").toBool());
	w.press(Qt::Key_Down);
	EXPECT_EQ(list->property("currentIndex").toInt(), index + 1);

	// Follow a link from an unselected occurrence while two others are
	// chosen. The cursor moves independently of that selection.
	w.press(Qt::Key_Down, Qt::ShiftModifier);
	w.press(Qt::Key_Down);
	ASSERT_EQ(list->property("chosenCount").toInt(), 2);
	ASSERT_FALSE(w.target()->activeFocusItem()->property("picked").toBool());
	w.press(Qt::Key_Menu);
	for (int i = 0; i < 5; ++i) w.press(Qt::Key_Down);
	ASSERT_EQ(w.focus(), "menu item: Open the album");
	w.press(Qt::Key_Return);
	ASSERT_EQ(w.heading(), "Key Album");
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_EQ(w.heading(), "Long mix");
	ASSERT_TRUE(list);
	EXPECT_EQ(list->property("currentIndex").toInt(), index + 3);
	EXPECT_EQ(list->property("chosenCount").toInt(), 2);
	EXPECT_FALSE(w.target()->activeFocusItem()->property("picked").toBool());
	for (int i = 0; i < 2; ++i) {
		w.press(Qt::Key_Up);
		EXPECT_TRUE(w.target()->activeFocusItem()->property("picked").toBool());
	}
	w.press(Qt::Key_Up);
	EXPECT_FALSE(w.target()->activeFocusItem()->property("picked").toBool());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, BackThroughAlbumsAndArtists) {
	qputenv("ARIETTA_CD_DRIVES", "");
	Music music("window-albums-back");
	for (int i = 10; i < 58; ++i) {
		const auto n = std::to_string(i);
		music.put("Zen Band - Volume " + n + " (2020)/01 - Song.wav", 0.1);
		music.put("Band " + n + " - Single (2021)/01 - Song.wav", 0.1);
	}
	{
		arietta::Library lib(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	// The same round trip from the album grid, album list and artist's albums.
	for (const QString& mode : {QStringLiteral("grid"), QStringLiteral("list"), QStringLiteral("artist")}) {
		SCOPED_TRACE(mode.toStdString());
		const bool artist = mode == "artist";
		Window w(music, artist ? QStringLiteral("artists") : QStringLiteral("albums"));
		ASSERT_NE(w.window, nullptr);
		QString person;
		if (artist) {
			ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("row: Band "); }));
			w.press(Qt::Key_End);
			person = w.focus();
			ASSERT_TRUE(person.startsWith("row: Zen Band")) << person.toStdString();
			w.press(Qt::Key_Return);
			ASSERT_EQ(w.heading(), "Zen Band");
			ASSERT_EQ(w.library.artistAlbums()->count(), 48);
		} else {
			w.library.setAlbumsView({{"words", "volume"}, {"sort", "title"}, {"down", true}, {"list", mode == "list"}});
			ASSERT_EQ(w.library.albums()->count(), 48);
		}
		const auto filter = w.library.albumsView();
		ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("row: Volume "); })) << w.focus().toStdString();
		w.press(Qt::Key_End);
		w.press(Qt::Key_PageUp);
		w.settle(400);
		const QString album = w.focus();
		QPointer<QQuickItem> view = w.target()->activeFocusItem();
		while (view && !view->property("currentIndex").isValid()) view = view->parentItem();
		ASSERT_TRUE(view);
		const int index = view->property("currentIndex").toInt();
		const double top = view->property("contentY").toDouble();
		ASSERT_GT(top, 0);
		w.press(Qt::Key_Return);
		ASSERT_TRUE(w.heading().startsWith("Volume "));
		w.press(Qt::Key_Left, Qt::AltModifier);
		w.settle();
		ASSERT_TRUE(view);
		EXPECT_EQ(w.focus().toStdString(), album.toStdString());
		EXPECT_EQ(view->property("currentIndex").toInt(), index);
		EXPECT_NEAR(view->property("contentY").toDouble(), top, 1);
		EXPECT_EQ(w.library.albumsView(), filter);
		w.press(mode == "list" ? Qt::Key_Down : Qt::Key_Right);
		EXPECT_EQ(view->property("currentIndex").toInt(), index + 1);
		if (artist) {
			w.press(Qt::Key_Left, Qt::AltModifier);
			EXPECT_EQ(w.focus().toStdString(), person.toStdString());
			w.press(Qt::Key_Up);
			EXPECT_TRUE(w.focus().startsWith("row: Other Band")) << w.focus().toStdString();
		}
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
}

TEST(Window, ArtistLinksAndBackRestoreTheRightAlbum) {
	Music music("window-artist-link");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto open = [&](int row) {
		QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, w.library.albums()->value(row, "albumId")));
		w.settle();
	};
	open(0);
	ASSERT_EQ(w.heading(), QStringLiteral("Key Album"));
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.endsWith(QStringLiteral("Open artist Key Band")); }));
	const auto artistLink = w.focus();
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.heading(), QStringLiteral("Key Band"));
	ASSERT_EQ(w.library.artistAlbums()->count(), 1);
	EXPECT_EQ(w.library.artistAlbums()->value(0, "title").toString(), "Key Album");
	open(1);
	EXPECT_EQ(w.heading(), QStringLiteral("Other Album"));
	w.press(Qt::Key_Left, Qt::AltModifier);
	EXPECT_EQ(w.heading(), QStringLiteral("Key Band"));
	w.press(Qt::Key_Left, Qt::AltModifier);
	EXPECT_EQ(w.heading(), QStringLiteral("Key Album"));
	EXPECT_EQ(w.library.albumTracks()->count(), 2);
	EXPECT_EQ(w.focus().toStdString(), artistLink.toStdString());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, BrowseFiltersCanBeRemovedWithThePanelClosed) {
	Music music("window-filter-panel");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto filters = QStringLiteral("button: Filters");
	ASSERT_TRUE(w.tab_to(filters));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith(QStringLiteral("choice: Kind")); }));
	w.press(Qt::Key_Return);
	w.press(Qt::Key_Down);
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.library.albums()->count(), 0);
	ASSERT_TRUE(w.tab_to(filters, true));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Remove filter DSD")));
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.library.albums()->count(), 2);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Shuffle")));
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Albums at random"));
	w.press(Qt::Key_Escape);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, FocusModeAlwaysHasAWayBack) {
	Music music("window-focus-mode");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.press(Qt::Key_F11);
	EXPECT_TRUE(w.window->property("focusedPlayer").toBool());
	w.press(Qt::Key_Escape);
	EXPECT_FALSE(w.window->property("focusedPlayer").toBool());
	EXPECT_EQ(w.heading(), QStringLiteral("Now playing"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// An album opened and played with the keys alone: a page of the rail, the albums, Enter, the
// tracks, Enter; then Escape gives the space bar back to the player.
TEST(Window, AnAlbumIsOpenedAndPlayedWithTheKeysAlone) {
	Music music("window-play");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("page: Albums")));
	w.press(Qt::Key_Space);
	EXPECT_EQ(w.heading(), QStringLiteral("Albums"));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Key Album, Key Band")); })) << w.focus().toStdString();
	w.press(Qt::Key_Right);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Other Album"))) << w.focus().toStdString();
	w.press(Qt::Key_Left);
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.heading(), QStringLiteral("Key Album"));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: 1. First")); })) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: 2. Second"))) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.title() == QStringLiteral("Second"); }, 5000));
	// The keys are still on the row; Escape takes them off, and the space bar pauses.
	w.press(Qt::Key_Escape);
	EXPECT_EQ(w.focus(), QStringLiteral("(nothing)"));
	EXPECT_EQ(w.heading(), QStringLiteral("Key Album"));        // the page stayed
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	// Escape again, with nothing to take the keys off: back to the albums.
	w.press(Qt::Key_Escape);
	EXPECT_EQ(w.heading(), QStringLiteral("Albums"));
}

// What else can be done with a row is in its menu: the menu key on a track, then "Add to the
// queue"; and a track is rated with the number keys.
TEST(Window, ARowsMenuAndARatingFromTheKeyboard) {
	Music music("window-menu");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("album:1"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: 1. First")); })) << w.focus().toStdString();
	const int before = w.playback.queue()->count();
	w.press(Qt::Key_Menu);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("menu item: Play from here"))) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Add to the queue"));
	w.press(Qt::Key_Return);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() == before + 1; }, 3000));
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: 1. First"))) << "the keys go back to the row: " << w.focus().toStdString();
	w.press(Qt::Key_4);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus().contains(QStringLiteral("rated 4 of 5")); }, 3000)) << w.focus().toStdString();
	w.press(Qt::Key_0);
	EXPECT_TRUE(QTest::qWaitFor([&] { return !w.focus().contains(QStringLiteral("rated")); }, 3000)) << w.focus().toStdString();
}

// Several tracks chosen from the keyboard (KeyedList.qml): a plain move chooses the row the keys
// land on, Shift+Down widens the choice, Ctrl+A chooses all, Escape none (the window's Escape
// only after that), Ctrl+Space one more or one less; the bar under the rows says how many, and
// every button of it has a name; the menu key on a chosen row offers what can be done with all of
// them, a rating key rates them all, and Space still plays and pauses. The columns of the table
// are chosen from the menu of a heading.
TEST(Window, ManyTracksChosenByKeysAndClicks) {
	Music music("window-many");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: First")); })) << w.focus().toStdString();
	QQuickItem* list = w.target()->activeFocusItem();            // the row, and the list it is in
	while (list && !list->property("chosenCount").isValid()) list = list->parentItem();
	ASSERT_NE(list, nullptr);
	const auto chosen = [&] { return list->property("chosenCount").toInt(); };
	const auto shown = [&](const QString& button) {
		bool found = false;
		std::function<void(QAccessibleInterface*, int)> walk = [&](QAccessibleInterface* node, int depth) {
			if (found || !node || !node->isValid() || depth > 80 || node->state().invisible) return;
			if (node->role() == QAccessible::Button && node->text(QAccessible::Name) == button) found = true;
			for (int i = 0; i < node->childCount(); ++i) walk(node->child(i), depth + 1);
		};
		walk(QAccessible::queryAccessibleInterface(w.target()), 0);
		return found;
	};
	w.press(Qt::Key_Down);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Second"))) << w.focus().toStdString();
	EXPECT_EQ(chosen(), 1);
	w.press(Qt::Key_Up);
	EXPECT_EQ(chosen(), 1);
	EXPECT_FALSE(shown(QStringLiteral("Choose none")));
	w.press(Qt::Key_Down, Qt::ShiftModifier);
	EXPECT_EQ(chosen(), 2);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Second"))) << w.focus().toStdString();
	EXPECT_TRUE(shown(QStringLiteral("Choose none")));
	EXPECT_TRUE(shown(QStringLiteral("Add to a playlist…")));
	EXPECT_TRUE(w.unnamed().isEmpty()) << joined(w.unnamed()).toStdString();
	w.press(Qt::Key_Escape);
	EXPECT_EQ(chosen(), 0);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Second"))) << "the keys stay on the list: " << w.focus().toStdString();
	w.press(Qt::Key_A, Qt::ControlModifier);
	EXPECT_EQ(chosen(), 3);
	w.press(Qt::Key_Space, Qt::ControlModifier);
	EXPECT_EQ(chosen(), 2);
	w.press(Qt::Key_Space, Qt::ControlModifier);
	EXPECT_EQ(chosen(), 3);

	// The menu of a chosen row is about all of them.
	const int before = w.playback.queue()->count();
	w.press(Qt::Key_Menu);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Play"));
	w.press(Qt::Key_Down);
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Add to the queue"));
	w.press(Qt::Key_Return);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() == before + 3; }, 3000)) << w.playback.queue()->count();
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Second"))) << w.focus().toStdString();
	const auto ratings = [&] {
		QStringList all;
		for (const QVariant& r : w.library.tracks()->values(QStringLiteral("rating"))) all << r.toString();
		return all.join(QStringLiteral(" "));
	};
	w.press(Qt::Key_4);
	EXPECT_TRUE(QTest::qWaitFor([&] { return ratings() == QStringLiteral("8 8 8"); }, 3000)) << ratings().toStdString();
	w.press(Qt::Key_0);
	EXPECT_TRUE(QTest::qWaitFor([&] { return ratings() == QStringLiteral("0 0 0"); }, 3000)) << ratings().toStdString();
	// Space is the player's wherever the keys are.
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.playing(); }, 3000));
	w.playback.stop();
	w.press(Qt::Key_Escape);
	EXPECT_EQ(chosen(), 0);

	// The pointer: Ctrl+click adds a row, Shift+click the rows from there, a plain click one alone.
	const auto click = [&](int index, Qt::KeyboardModifiers modifiers) {
		QQuickItem* row = nullptr;
		QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, index));
		ASSERT_NE(row, nullptr);
		QTest::mouseClick(w.target(), Qt::LeftButton, modifiers, row->mapToScene(QPointF(40, row->height() / 2)).toPoint());
		w.settle(60);
	};
	click(2, Qt::ControlModifier);
	EXPECT_EQ(chosen(), 1);
	click(0, Qt::ShiftModifier);
	EXPECT_EQ(chosen(), 3);
	click(1, Qt::ControlModifier);
	EXPECT_EQ(chosen(), 2);
	click(1, Qt::NoModifier);
	EXPECT_EQ(chosen(), 1);

	// The columns: from the menu of a heading, kept in the view's choices; the title stays.
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("heading: Title")); })) << w.focus().toStdString();
	w.press(Qt::Key_Menu);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Artist")) << "the title cannot be hidden, so the keys begin on the next";
	w.press(Qt::Key_Return);
	EXPECT_TRUE(QTest::qWaitFor([&] { return !w.library.tracksView().value(QStringLiteral("columns")).toStringList().contains(QStringLiteral("artist")); }, 3000));
	EXPECT_TRUE(w.library.tracksView().value(QStringLiteral("columns")).toStringList().contains(QStringLiteral("album")));
	EXPECT_TRUE(w.unnamed().isEmpty()) << joined(w.unnamed()).toStdString();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Every mark of a track's rating in the tracks table can be clicked with the pointer on its row.
// Until 2026-12-13 the row's "+ playlist, next, + queue", shown under the pointer, were laid over
// the last columns: in a wide window they hid two of the five marks, and at 1280 pixels, where the
// rating is the last column shown, all of them; laid over the end of the names then, they hid the
// album's name in a laptop's window.
TEST(Window, EveryMarkOfARatingInTheTracksTableCanBeClicked) {
	Music music("window-rating");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: First")); })) << w.focus().toStdString();
	QQuickItem* list = w.target()->activeFocusItem();
	while (list && !list->property("chosenCount").isValid()) list = list->parentItem();
	ASSERT_NE(list, nullptr);
	QQuickItem* row = nullptr;
	QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, 0));
	ASSERT_NE(row, nullptr);
	std::function<QQuickItem*(QQuickItem*)> rating_in = [&](QQuickItem* item) -> QQuickItem* {
		if (item->property("pointed").isValid()) return item;
		for (QQuickItem* child : item->childItems())
			if (QQuickItem* found = rating_in(child)) return found;
		return nullptr;
	};
	QQuickItem* rating = rating_in(row);
	ASSERT_NE(rating, nullptr);
	QList<QQuickItem*> marks;                  // its five marks, which say whether the pointer is on them
	std::function<void(QQuickItem*)> marks_in = [&](QQuickItem* item) {
		if (item->property("pointedAt").isValid()) marks << item;
		for (QQuickItem* child : item->childItems()) marks_in(child);
	};
	marks_in(rating);
	ASSERT_EQ(marks.size(), 5);
	const auto rating_of_first = [&] { return w.library.tracks()->values(QStringLiteral("rating")).value(0).toInt(); };
	QTest::mouseMove(w.target(), row->mapToScene(QPointF(40, row->height() / 2)).toPoint());
	w.settle(60);
	for (int mark = 5; mark >= 1; --mark) {
		QQuickItem* m = marks[mark - 1];
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, m->mapToScene(QPointF(m->width() / 2, m->height() / 2)).toPoint());
		EXPECT_TRUE(QTest::qWaitFor([&] { return rating_of_first() == mark * 2; }, 3000)) << "mark " << mark << ": " << rating_of_first();
	}

	// Nothing shown under the pointer covers a name or a mark: the row's menu has room of its own
	// at the row's end (the words laid over the end of the names hid the album's name, 2026-12-13),
	// and a click on it offers what a right click does.
	std::function<QQuickItem*(QQuickItem*)> more_in = [&](QQuickItem* item) -> QQuickItem* {
		if (item->property("rowMenu").isValid()) return item;
		for (QQuickItem* child : item->childItems())
			if (QQuickItem* found = more_in(child)) return found;
		return nullptr;
	};
	QQuickItem* more = more_in(row);
	ASSERT_NE(more, nullptr);
	EXPECT_TRUE(more->isVisible());
	const QRectF more_at = more->mapRectToScene(QRectF(0, 0, more->width(), more->height()));
	EXPECT_LE(more_at.right(), row->mapRectToScene(QRectF(0, 0, row->width(), row->height())).right());
	std::function<void(QQuickItem*)> clear_of = [&](QQuickItem* item) {
		if (item == more) return;
		const bool shows = item->isVisible() && item->width() > 0 && (!item->property("text").toString().isEmpty() || item->property("pointedAt").isValid());
		if (shows) {
			const QRectF at = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
			EXPECT_FALSE(at.intersects(more_at)) << "the row's menu lies over \"" << item->property("text").toString().toStdString() << "\"";
		}
		for (QQuickItem* child : item->childItems()) clear_of(child);
	};
	clear_of(row);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, more_at.center().toPoint());
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus() == QStringLiteral("menu item: Play from here"); }, 3000)) << w.focus().toStdString();
	w.press(Qt::Key_Escape);
}

// An item under `item` (itself included) that has the property `name`; null where none has.
QQuickItem* item_with(QQuickItem* item, const char* name) {
	if (!item) return nullptr;
	if (item->property(name).isValid()) return item;
	for (QQuickItem* child : item->childItems())
		if (QQuickItem* found = item_with(child, name)) return found;
	return nullptr;
}

// The queue shows each entry's album picture, and an entry is dragged by its grip (where its number
// is, under the pointer) to where it is to play. Until 2026-12-14 it had neither: no picture, and
// moving meant "up" and "down" one place at a time.
TEST(Window, TheQueueShowsPicturesAndItsEntriesAreDraggedWhereTheyAreToPlay) {
	Music music("window-queue");
	{
		// A picture for one album; the other has none.
		QImage picture(64, 64, QImage::Format_RGB32);
		picture.fill(Qt::darkCyan);
		ASSERT_TRUE(picture.save(QString::fromStdString((music.dir / "music" / "Key Band - Key Album (2020)" / "cover.png").generic_string())));
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("queue"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	qint64 key = 0, other = 0;
	for (int i = 0; i < w.library.albums()->count(); ++i) {
		const QString title = w.library.albums()->value(i, "title").toString();
		if (title == QStringLiteral("Key Album")) key = w.library.albums()->value(i, "albumId").toLongLong();
		if (title == QStringLiteral("Other Album")) other = w.library.albums()->value(i, "albumId").toLongLong();
	}
	ASSERT_GT(key, 0);
	ASSERT_GT(other, 0);
	w.playback.queueAlbum(key, false);
	w.playback.queueAlbum(other, false);
	const auto titles = [&] { return w.playback.queue()->values(QStringLiteral("title")); };
	ASSERT_TRUE(QTest::qWaitFor([&] { return titles().size() == 3; }, 3000));
	EXPECT_EQ(titles(), (QVariantList{QStringLiteral("First"), QStringLiteral("Second"), QStringLiteral("Only")}));
	w.settle(300);

	QQuickItem* list = item_with(w.window->contentItem(), "dragFrom");
	ASSERT_NE(list, nullptr);
	const auto row_at = [&](int i) {
		QQuickItem* row = nullptr;
		QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, i));
		return row;
	};
	ASSERT_NE(row_at(2), nullptr);
	// The pictures: the album's where it has one, its letters where not.
	const auto picture_of = [&](int i) { return item_with(row_at(i), "source")->property("source").toString(); };
	EXPECT_TRUE(picture_of(0).startsWith(QStringLiteral("image://cover/"))) << picture_of(0).toStdString();
	EXPECT_EQ(picture_of(1), picture_of(0));
	EXPECT_TRUE(picture_of(2).isEmpty()) << picture_of(2).toStdString();

	// The first entry dragged below the last: it plays last.
	QQuickItem* grip = item_with(row_at(0), "queueGrip");
	ASSERT_NE(grip, nullptr);
	const QPoint from = grip->mapToScene(QPointF(grip->width() / 2, grip->height() / 2)).toPoint();
	QQuickItem* last = row_at(2);
	const QPoint to = last->mapToScene(QPointF(grip->width() / 2, last->height() * 0.8)).toPoint();
	QTest::mouseMove(w.target(), from);
	w.settle(60);
	QTest::mousePress(w.target(), Qt::LeftButton, Qt::NoModifier, from);
	for (int step = 1; step <= 8; ++step) {
		QTest::mouseMove(w.target(), from + (to - from) * step / 8);
		w.settle(20);
	}
	EXPECT_EQ(list->property("dropAt").toInt(), 3);         // the line is drawn below the last
	QTest::mouseRelease(w.target(), Qt::LeftButton, Qt::NoModifier, to);
	EXPECT_TRUE(QTest::qWaitFor([&] { return titles() == QVariantList{QStringLiteral("Second"), QStringLiteral("Only"), QStringLiteral("First")}; }, 3000))
	    << titles().size();
	EXPECT_EQ(list->property("dragFrom").toInt(), -1);

	// Let go where it was: nothing moves.
	QQuickItem* second_grip = item_with(row_at(1), "queueGrip");
	ASSERT_NE(second_grip, nullptr);
	const QPoint there = second_grip->mapToScene(QPointF(second_grip->width() / 2, second_grip->height() / 2)).toPoint();
	QTest::mouseMove(w.target(), there);
	QTest::mousePress(w.target(), Qt::LeftButton, Qt::NoModifier, there);
	QTest::mouseMove(w.target(), there + QPoint(0, 3));
	QTest::mouseRelease(w.target(), Qt::LeftButton, Qt::NoModifier, there + QPoint(0, 3));
	w.settle(200);
	EXPECT_EQ(titles(), (QVariantList{QStringLiteral("Second"), QStringLiteral("Only"), QStringLiteral("First")}));
}

// The equaliser's page with no profile in use offers the ways to one: it said "No profile is in
// use" and nothing more (a dead end).
namespace {
QStringList shown_words(QQuickItem* item);   // (below)
}

TEST(Window, TheEqualisersPageWithNoProfileOffersOne) {
	Music music("window-eq-none");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("eq"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	ASSERT_TRUE(w.playback.eqName().isEmpty());
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Load a profile"))) << w.focus().toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Make a new one"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.eqName() == QStringLiteral("My profile"); }, 3000)) << w.playback.eqName().toStdString();
	EXPECT_EQ(w.playback.eqBands()->count(), 1);
	EXPECT_EQ(w.heading(), QStringLiteral("Equaliser  ·  My profile"));
	// Switched off on the page, the profile kept is among the choices there.
	w.playback.chooseEq(QString());
	w.settle(100);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: My profile"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.eqName() == QStringLiteral("My profile"); }, 3000));
	// Changed and kept by its button: the page says nothing more of changes, and is left without a
	// question. "Keep" left both buttons there, doing nothing, and the question came at "Back"
	// (2026-12-14, the first profile made on the page).
	w.playback.setEqBand(0, QStringLiteral("bell"), 201, -7.6, 1.0, true);
	w.settle(100);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Keep"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_FALSE(w.playback.eqUnkept());
	EXPECT_FALSE(shown_words(w.window->contentItem()).contains(QStringLiteral("As it was")));
	QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
	ASSERT_NE(question, nullptr);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	w.settle(200);
	EXPECT_FALSE(question->property("opened").toBool()) << "asked about changes that were kept";
	EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("albums"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// An album's page: what is done less often is under "More…" (it was three buttons more in the
// column under the picture); its rows say how often each track was played.
TEST(Window, AnAlbumsPageKeepsWhatIsDoneLessOftenInAMenu) {
	Music music("window-album-more");
	qputenv("ARIETTA_CD_DRIVES", "");
	qint64 key = 0;
	{
		arietta::Library library(music.db.toStdString());
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Key Album") key = a.id;
		ASSERT_GT(key, 0);
		const arietta::TrackRow first = library.album_tracks(key).front();
		for (int i = 0; i < 3; ++i) library.count_play(first.id);
	}
	Window w(music, QStringLiteral("album:%1").arg(key));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: More for this album"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus() == QStringLiteral("menu item: Add to a playlist…"); }, 3000)) << w.focus().toStdString();
	QStringList offered;
	for (int i = 0; i < 6; ++i) {
		offered << w.focus();
		w.press(Qt::Key_Down);
	}
	EXPECT_TRUE(offered.contains(QStringLiteral("menu item: Edit tags"))) << joined(offered).toStdString();
	EXPECT_TRUE(offered.contains(QStringLiteral("menu item: Write as other files"))) << joined(offered).toStdString();
	EXPECT_TRUE(offered.contains(QStringLiteral("menu item: Show the folder"))) << joined(offered).toStdString();
	w.press(Qt::Key_Escape);
	// The first track was played three times; the row says so (to a screen reader too).
	EXPECT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: 1. First")); })) << w.focus().toStdString();
	EXPECT_TRUE(w.focus().contains(QStringLiteral("3 plays"))) << w.focus().toStdString();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The home page: the albums played lately (the latest first) and added lately, an album opened
// from there; an ordinary start opens at it once the library has music.
// The visuals: in the rail, chosen by number, letter or arrow (the choice kept), and the
// whole screen asked for by F and left by Escape.
TEST(Window, TheVisualsAreChosenByTheKeys) {
	Music music("window-visuals");
	Window w(music, QString());
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	w.playback.setSetting(QStringLiteral("visual"), 23);   // retired Wormhole
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
	w.settle(200);
	EXPECT_EQ(w.heading(), QStringLiteral("Visuals"));
	EXPECT_TRUE(w.playback.tap()->wanted()) << "the page looks";
	w.window->hide();
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.tap()->wanted(); }, 1200));
	w.window->show();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.tap()->wanted(); }, 1200));
	const QStringList words = shown_words(w.window->contentItem());
	for (const char* name : {"Oscilloscope", "Spectral landscape", "Spectrum bars", "VU meters", "Levels", "Arietta",
	                         "Album", "Spectrogram", "Vectorscope", "Magnetic field", "Neon Harbour", "Soundstage", "Resonance", "Constellation", "Vinyl", "Pop out",
	                         "Whole screen"})
		EXPECT_TRUE(words.contains(QString::fromUtf8(name))) << name;
	for (const char* name : {"Ink", "Aurora", "Wormhole", "Black hole", "Spectrum", "Liquid metal", "Cymatics", "Oscilloscope art", "Audio DNA"})
		EXPECT_FALSE(words.contains(QString::fromUtf8(name))) << name;
	const auto experiments = [&] { return w.window->findChildren<SoundArt*>().size(); };
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 11);
	EXPECT_EQ(experiments(), 1);
	w.press(Qt::Key_3);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 2);
	w.press(Qt::Key_2);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 11);
	w.press(Qt::Key_4);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 3);
	w.press(Qt::Key_Right);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 4);
	w.press(Qt::Key_7);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 6);
	w.press(Qt::Key_8);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 7);
	w.press(Qt::Key_9);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 8);
	ASSERT_TRUE(QTest::qWaitFor([&] { return experiments() == 0; }, 1200));
	w.press(Qt::Key_L);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 11);
	EXPECT_EQ(experiments(), 1);
	w.press(Qt::Key_G);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 13);
	w.press(Qt::Key_N);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 22);
	ASSERT_TRUE(QTest::qWaitFor([&] { return experiments() == 1; }, 1200));
	const auto stereo = [&] { return w.window->findChildren<StereoArt*>().size(); };
	EXPECT_EQ(stereo(), 0);
	w.press(Qt::Key_S);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 16);
	EXPECT_EQ(stereo(), 1);
	w.press(Qt::Key_R);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 17);
	w.press(Qt::Key_C);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 19);
	w.press(Qt::Key_V);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 20);
	ASSERT_TRUE(QTest::qWaitFor([&] { return stereo() == 1 && experiments() == 0; }, 1200)) << "only the one in view draws";
	w.press(Qt::Key_W);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 20) << "retired key";
	w.press(Qt::Key_1);
	ASSERT_TRUE(QTest::qWaitFor([&] { return experiments() == 0 && stereo() == 0; }, 1200)) << "the old pictures stop after the fade";
	w.press(Qt::Key_Left);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 20) << "round to the last";
	w.press(Qt::Key_N);
	// A user resize can be newer than the desktop's last saved geometry.
	const QSize normal(1037, 661);
	w.window->resize(normal);
	w.press(Qt::Key_F);
	w.settle(100);
	EXPECT_TRUE(w.window->property("focusedPlayer").toBool());
	EXPECT_EQ(w.window->visibility(), QWindow::FullScreen);
	auto* bar = w.window->findChild<QQuickItem*>(QStringLiteral("nowBar"));
	auto* screen = w.window->findChild<QQuickItem*>(QStringLiteral("visualScreen"));
	ASSERT_TRUE(bar && screen);
	EXPECT_FALSE(bar->isVisible());
	EXPECT_EQ(screen->size().toSize(), w.window->size());
	w.press(Qt::Key_Escape);
	EXPECT_TRUE(bar->isVisible());
	w.settle(100);
	EXPECT_FALSE(w.window->property("focusedPlayer").toBool());
	EXPECT_EQ(w.window->visibility(), QWindow::Windowed);
	EXPECT_EQ(w.window->size(), normal);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.desktop.windowKept().value("width").toInt() == normal.width(); }, 1500));
	EXPECT_EQ(w.desktop.windowKept().value("height").toInt(), normal.height());

	w.window->showMaximized();
	w.settle();
	w.press(Qt::Key_F11);
	EXPECT_EQ(w.window->visibility(), QWindow::FullScreen);
	w.press(Qt::Key_F11);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.window->visibility() == QWindow::Maximized; }, 1500));
	EXPECT_TRUE(w.desktop.windowKept().value("maximized").toBool());
	w.window->showNormal();
	w.settle();
	EXPECT_EQ(w.window->size(), normal);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	w.settle(200);
	EXPECT_FALSE(w.playback.tap()->wanted()) << "nobody looks: nothing is copied";

	auto* floating = w.window->findChild<QQuickWindow*>(QStringLiteral("floatingVisual"));
	ASSERT_TRUE(floating);
	EXPECT_FALSE(floating->isVisible());
	const auto pop = [&] {
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
		w.settle();
		auto* button = w.window->findChild<QQuickItem*>(QStringLiteral("popVisual"));
		ASSERT_TRUE(button && button->isVisible());
		ASSERT_TRUE(QMetaObject::invokeMethod(button, "clicked"));
		w.settle();
	};
	pop();
	EXPECT_EQ(w.heading(), QStringLiteral("Albums"));
	ASSERT_TRUE(floating->isVisible());
	EXPECT_EQ(floating->size(), QSize(560, 315));
	floating->resize(720, 405);
	EXPECT_TRUE(w.playback.tap()->wanted());
	EXPECT_EQ(experiments(), 1);
	w.window->requestActivate();
	ASSERT_TRUE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == w.window; }));
	w.press(Qt::Key_V);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 22) << "browsing keeps its keys";
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("settings"))));
	w.settle();
	EXPECT_TRUE(floating->isVisible());
	EXPECT_EQ(floating->size(), QSize(720, 405));
	floating->requestActivate();
	ASSERT_TRUE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == floating; }));
	QTest::keyClick(floating, Qt::Key_V);
	w.settle();
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 20);
	floating->close();
	w.settle();
	EXPECT_FALSE(floating->isVisible());
	EXPECT_FALSE(w.playback.tap()->wanted());
	pop();
	EXPECT_EQ(w.heading(), QStringLiteral("Settings"));
	floating->requestActivate();
	ASSERT_TRUE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == floating; }));
	QTest::keyClick(floating, Qt::Key_Escape);
	w.settle();
	EXPECT_FALSE(floating->isVisible());
	pop();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
	w.settle();
	EXPECT_FALSE(floating->isVisible());
	EXPECT_TRUE(w.playback.tap()->wanted());
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	w.settle();
	EXPECT_FALSE(w.playback.tap()->wanted());
}

TEST(Window, TheHomePageHasWhatWasPlayedAndAddedLately) {
	Music music("window-home");
	qputenv("ARIETTA_CD_DRIVES", "");
	qint64 other = 0;
	arietta::TrackRow left, closed_on;
	{
		arietta::Library library(music.db.toStdString());
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Other Album") other = a.id;
		ASSERT_GT(other, 0);
		library.count_play(library.album_tracks(other).front().id);
		left = library.album_tracks(other).back();
		library.note_left(left.id, 600, 1500, false);   // as a long track left ten minutes in
		// The song Arietta was left on, a moment in: what "play" goes on with.
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Key Album") closed_on = library.album_tracks(a.id).front();
		ASSERT_GT(closed_on.id, 0);
		const std::string queue = "[{\"path\": \"" + closed_on.path + "\", \"subtrack\": -1, \"from\": 0, \"to\": 0, \"title\": \"" +
		                          closed_on.title + "\", \"artist\": \"" + closed_on.artist + "\", \"album\": \"Key Album\", \"seconds\": " +
		                          std::to_string(closed_on.seconds) + ", \"track\": " + std::to_string(closed_on.id) + "}]";
		std::ofstream((music.dir / "state.json.queue").generic_string()) << queue;
		std::ofstream((music.dir / "state.json").generic_string()) << "{\"version\": 1, \"index\": 0, \"position\": 0.5}";
	}
	Window w(music, QString());
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("home"));
	EXPECT_EQ(w.heading(), QStringLiteral("Home"));
	const QVariantMap home = w.library.home();
	ASSERT_EQ(home.value("played").toList().size(), 1);
	EXPECT_EQ(home.value("played").toList().front().toMap().value("albumId").toLongLong(), other);
	EXPECT_EQ(home.value("added").toList().size(), 2);
	ASSERT_EQ(home.value("goOn").toList().size(), 1);
	const QVariantMap going = home.value("goOn").toList().front().toMap();
	EXPECT_EQ(going.value("trackId").toLongLong(), left.id);
	EXPECT_DOUBLE_EQ(going.value("place").toDouble(), 600);
	const QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Played lately"))) << joined(words).toStdString();
	EXPECT_TRUE(words.contains(QStringLiteral("Added lately")));
	EXPECT_TRUE(words.contains(QStringLiteral("Go on")));
	EXPECT_TRUE(words.contains(going.value("placeText").toString()));
	// First the song Arietta was left on: "Go on" means that too.
	const QVariantMap waiting = w.playback.waitingSong();
	ASSERT_EQ(waiting.value("trackId").toLongLong(), closed_on.id) << joined(words).toStdString();
	EXPECT_DOUBLE_EQ(waiting.value("place").toDouble(), 0.5);
	EXPECT_TRUE(words.contains(waiting.value("placeText").toString())) << joined(words).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Go on with ") + waiting.value("title").toString() + QStringLiteral(" at ") + waiting.value("placeText").toString()))
	    << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.trackId() == closed_on.id; }, 5000));
	EXPECT_GE(w.playback.position(), 0.45) << "from the place it was left";
	EXPECT_TRUE(w.playback.waitingSong().isEmpty()) << "nothing waits while it plays";
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Other Album by Other Band"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.library.album().value("albumId").toLongLong() == other; }, 3000));
	// "Go on" plays the track left in the middle (from its place, where the track is that long).
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("home"))));
	w.settle(300);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Go on with ") + going.value("title").toString() + QStringLiteral(" at ") + going.value("placeText").toString()))
	    << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.trackId() == left.id; }, 5000));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A step of the way on "now playing" leads to the setting behind it, as Roon's signal path does:
// the equaliser's step to its editor, the device's to Settings' Output, the file's to its album.
// Which step is which the engine says (Processor::kind), not its words.
TEST(Window, AStepOfTheWayLeadsToItsSetting) {
	Music music("window-path-steps");
	qputenv("ARIETTA_CD_DRIVES", "");
	const fs::path profile = music.dir / "Phones ParametricEQ.txt";
	{
		std::FILE* f = std::fopen(profile.generic_string().c_str(), "wb");
		const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 1000 Hz Gain 2.0 dB Q 1.40\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	}
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.playback.importEq(QUrl::fromLocalFile(QString::fromStdString(profile.generic_string()))));
	w.playback.playAlbum(1, 0);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.pathKinds().contains(QStringLiteral("eq")); }, 8000))
	    << w.playback.pathKinds().join(QLatin1Char(',')).toStdString();
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	EXPECT_EQ(w.playback.pathKinds().size(), w.playback.pathStages().size());
	const QString eq_step = w.playback.pathStages().at(w.playback.pathKinds().indexOf(QStringLiteral("eq")));
	w.settle(200);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: ") + eq_step)) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.heading().startsWith(QStringLiteral("Equaliser")); }, 3000)) << w.heading().toStdString();
	// The device's step: Settings, Output.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("now"))));
	w.settle(300);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: ") + w.playback.devicePath())) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(200);
	EXPECT_EQ(w.window->property("place").toString(), QStringLiteral("settings"));
	EXPECT_EQ(w.playback.setting(QStringLiteral("settingsTab")).toString(), QStringLiteral("output"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The keys other players have: shuffle and repeat through their kinds, silence and the sound back
// at its level, and what plays rated with Ctrl and a figure, wherever the keys are.
TEST(Window, TheKeysOtherPlayersHave) {
	Music music("window-player-keys");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.playAlbum(1, 0);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.trackId() > 0; }, 5000));
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	const qint64 track = w.playback.trackId();

	const auto shuffle = [&] { return w.playback.shuffleMode(); };
	w.press(Qt::Key_S, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return shuffle() == 1; }, 3000));
	w.press(Qt::Key_S, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return shuffle() == 2; }, 3000));
	w.press(Qt::Key_S, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return shuffle() == 0; }, 3000));

	w.press(Qt::Key_R, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.repeat() == 1; }, 3000));
	w.press(Qt::Key_R, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.repeat() == 2; }, 3000));
	w.press(Qt::Key_R, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.repeat() == 0; }, 3000));

	w.playback.setVolumeDb(-9);
	ASSERT_TRUE(QTest::qWaitFor([&] { return std::abs(w.playback.volumeDb() + 9) < 0.01; }, 3000));
	w.press(Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.volumeDb() <= -100; }, 3000));
	w.press(Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return std::abs(w.playback.volumeDb() + 9) < 0.01; }, 3000)) << w.playback.volumeDb();

	// Faster, slower, as recorded and back (VLC's and mpv's keys).
	if (w.playback.speedPossible()) {
		const auto speed_is = [&](double x) { return QTest::qWaitFor([&] { return w.playback.speed() == x; }, 3000); };
		w.press(Qt::Key_BracketRight);
		EXPECT_TRUE(speed_is(1.05)) << w.playback.speed();
		w.press(Qt::Key_BracketLeft);
		EXPECT_TRUE(speed_is(1.0)) << w.playback.speed();
		w.press(Qt::Key_BracketLeft);
		EXPECT_TRUE(speed_is(0.95)) << w.playback.speed();
		w.press(Qt::Key_Equal);
		EXPECT_TRUE(speed_is(1.0)) << w.playback.speed();
		w.press(Qt::Key_Equal);
		EXPECT_TRUE(speed_is(0.95)) << w.playback.speed();
		w.playback.setSpeed(1.0);
		EXPECT_TRUE(speed_is(1.0));
	}

	// Also where the keys are on a row of another track: it is what plays that is rated.
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Key Album")); })) << w.focus().toStdString();
	w.press(Qt::Key_Right);
	ASSERT_TRUE(w.focus().startsWith(QStringLiteral("row: Other Album"))) << w.focus().toStdString();
	w.press(Qt::Key_3, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.library.ratingOf(track) == 6; }, 3000)) << w.library.ratingOf(track);
	w.press(Qt::Key_0, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.library.ratingOf(track) == 0; }, 3000));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The volume is set with the arrows; a choice is opened and chosen from with the keys, which
// then go back to it.
TEST(Window, SlidersAndChoicesFromTheKeyboard) {
	Music music("window-sliders");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("slider: Volume")));
	w.press(Qt::Key_Left);
	w.press(Qt::Key_Left);
	EXPECT_TRUE(QTest::qWaitFor([&] { return std::abs(w.playback.volumeDb() + 6) < 0.01; }, 2000)) << w.playback.volumeDb();
	w.press(Qt::Key_End);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.volumeDb() == 0; }, 2000)) << w.playback.volumeDb();
	// The order of the albums, a choice above them.
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("choice: Order")); })) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: "))) << "the list of the choice has the keys: " << w.focus().toStdString();
	w.press(Qt::Key_Escape);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("choice: Order"))) << w.focus().toStdString();
}

// The mini player stands in for the full window, never beside it: opened by the bar's button and
// by Ctrl+M, back by Ctrl+M, its own button and by closing it (which does not end Arietta). Its
// keys are the full window's, and everything on it says what it is.
// Closing the window or Ctrl+Q while a CD is ripped asks first: it ended the rip at once, the track
// in work lost and no log or cue sheet written (a damaged disc takes hours). "Stay" leaves the rip
// going; with nothing to lose, closing quits at once.
TEST(Window, QuittingWhileACdIsRippedAsksFirst) {
	Music music("window-quit-rip");
	// A disc long enough to be ripped for a while (no database is asked, so every track is read twice).
	const cd_test::Disc image = cd_test::write_disc("window-quit-rip", {{"Long One", "", 25000}, {"Long Two", "", 25000}}, "Long Disc", "Test Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	Window w(music, "");
	ASSERT_TRUE(w.window);
	int quits = 0;
	QObject::connect(&w.engine, &QQmlEngine::quit, [&] { ++quits; });
	QObject* question = w.window->findChild<QObject*>("quitQuestion");
	const auto asking = [&] { return question && question->property("opened").toBool(); };
	// Nothing to lose.
	w.window->close();
	w.settle();
	EXPECT_EQ(quits, 1);
	w.window->show();
	w.settle();

	w.discs.lookNow();
	ASSERT_TRUE(w.discs.present());
	const QString out = QString::fromStdString((music.dir / "rips").generic_string());
	w.ripper.start({{"folder", QUrl::fromLocalFile(out).toString()}, {"kind", "flac"}});
	ASSERT_EQ(w.ripper.state().value("state").toString(), "working");
	quits = 0;
	w.window->close();
	w.settle();
	EXPECT_EQ(quits, 0);
	EXPECT_TRUE(w.window->isVisible());
	ASSERT_TRUE(asking());
	EXPECT_TRUE(question->property("what").toString().contains("ripped")) << question->property("what").toString().toStdString();
	EXPECT_TRUE(w.tab_to("button: Stay"));
	w.press(Qt::Key_Space);
	EXPECT_FALSE(asking());
	EXPECT_EQ(quits, 0);
	EXPECT_EQ(w.ripper.state().value("state").toString(), "working");
	// Ctrl+Q asks the same, and "Quit" quits.
	w.press(Qt::Key_Q, Qt::ControlModifier);
	EXPECT_TRUE(asking());
	EXPECT_TRUE(w.tab_to("button: Quit"));
	w.press(Qt::Key_Space);
	EXPECT_EQ(quits, 1);
	EXPECT_EQ(w.ripper.state().value("state").toString(), "working");   // (the quit ends it, in main.cpp)
	w.ripper.stop();
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.ripper.state().value("state").toString() != "working"; }, 20000));
	qputenv("ARIETTA_CD_DRIVES", "");
	fs::remove(image.cue);
	fs::remove(fs::path(image.cue).replace_extension(".bin"));
}

// Sectors before track 1 the drive cannot give are said on the rip's page, not in the log alone:
// music may be hidden there. A disc whose pause there is read says nothing of it.
TEST(Window, APregapThatCouldNotBeReadIsSaidOnTheRipsPage) {
	EXPECT_TRUE(pregap_warning(0).isEmpty());
	Music music("window-pregap");
	const cd_test::Disc image = cd_test::write_disc("window-pregap", {{"One", "", 700}, {"Two", "", 600}}, "Hidden Disc", "Test Band", 60);
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	for (const bool bad : {false, true}) {
		SCOPED_TRACE(bad);
		qputenv("ARIETTA_CD_BAD_SECTORS", bad ? "20-49" : "");
		Window w(music, "");
		ASSERT_TRUE(w.window);
		w.discs.lookNow();
		ASSERT_TRUE(w.discs.present());
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openRip"));
		w.ripper.start({{"folder", QUrl::fromLocalFile(QString::fromStdString((music.dir / (bad ? "bad" : "good")).generic_string())).toString()}, {"kind", "flac"}});
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.ripper.state().value("state").toString() != "working"; }, 30000));
		const QVariantMap st = w.ripper.state();
		ASSERT_EQ(st.value("state").toString(), "done") << st.value("problem").toString().toStdString();
		EXPECT_EQ(st.value("results").toList().size(), 2);
		w.settle();
		QQuickItem* shown = nullptr;
		const std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
			if (!item->isVisible()) return;
			if (item->property("text").toString().startsWith(QStringLiteral("30 sectors before track 1 could not be read."))) shown = item;
			for (QQuickItem* child : item->childItems()) look(child);
		};
		look(w.window->contentItem());
		// (Scrolled to it, for the picture.)
		for (QQuickItem* up = shown; up; up = up->parentItem())
			if (up->property("contentY").isValid()) {
				up->setProperty("contentY", std::max(0.0, shown->mapToItem(up, QPointF()).y() + up->property("contentY").toDouble() - 200));
				break;
			}
		w.settle();
		EXPECT_EQ(shown != nullptr, bad) << st.value("log").toString().toStdString();
		if (const QByteArray to = qgetenv("ARIETTA_TEST_PICTURE"); bad && !to.isEmpty()) w.window->grabWindow().save(QString::fromLocal8Bit(to));
	}
	qunsetenv("ARIETTA_CD_BAD_SECTORS");
	qputenv("ARIETTA_CD_DRIVES", "");
	fs::remove(image.cue);
	fs::remove(fs::path(image.cue).replace_extension(".bin"));
}

TEST(Window, TheMiniPlayerInTheFullWindowsPlace) {
	Music music("window-mini");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_NE(w.mini, nullptr);
	// A window of its own: one that belonged to the full window would go with it.
	EXPECT_EQ(w.mini->transientParent(), nullptr);
	EXPECT_FALSE(w.mini->isVisible());
	// Both are never shown: looked at whenever the program runs its loop.
	bool both = false;
	QTimer look;
	QObject::connect(&look, &QTimer::timeout, [&] { both = both || (w.window->isVisible() && w.mini->isVisible()); });
	look.start(5);
	const auto mini_shown = [&] { return QTest::qWaitFor([&] { return w.mini->isVisible() && !w.window->isVisible(); }, 3000); };
	const auto full_shown = [&] { return QTest::qWaitFor([&] { return w.window->isVisible() && !w.mini->isVisible(); }, 3000); };
	const auto keys_to = [&](QQuickWindow* in) {
		w.keys_to = in == w.window ? nullptr : in;
		in->requestActivate();
		(void)QTest::qWaitForWindowActive(in);
		w.settle(60);
	};

	// (Repeated: the album of the test is two and a half seconds long.)
	w.playback.cycleRepeat();
	w.playback.playAlbum(1, 0);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.trackId() > 0; }, 5000));

	// The bar's button, from the keyboard.
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Mini player"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	ASSERT_TRUE(mini_shown());
	EXPECT_TRUE(w.desktop.mini());
	EXPECT_EQ(w.desktop.shownWindow(), w.mini);
	keys_to(w.mini);
	EXPECT_TRUE(w.unnamed().isEmpty()) << joined(w.unnamed()).toStdString();
	// Everything on it is reached by Tab and says what it is.
	QStringList reached;
	for (int i = 0; i < 14; ++i) {
		reached << w.focus();
		w.press(Qt::Key_Tab);
	}
	for (const QString& wanted : {QStringLiteral("button: Open the album"), QStringLiteral("button: The full window"), QStringLiteral("slider: Place in the track"),
	                              QStringLiteral("button: Previous track"), QStringLiteral("button: Pause"), QStringLiteral("button: Next track")})
		EXPECT_TRUE(reached.contains(wanted)) << wanted.toStdString() << " not in " << joined(reached).toStdString();
	EXPECT_TRUE(std::any_of(reached.begin(), reached.end(), [](const QString& f) { return f.startsWith(QStringLiteral("button: Now playing: ")); })) << joined(reached).toStdString();
	EXPECT_TRUE(std::any_of(reached.begin(), reached.end(), [](const QString& f) { return f.startsWith(QStringLiteral("button: Signal path")); })) << joined(reached).toStdString();
	// Escape takes the keys off what they are on; then the player's keys, as in the full window.
	w.press(Qt::Key_Escape);
	EXPECT_EQ(w.focus(), QStringLiteral("(nothing)"));
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return !w.playback.paused(); }, 3000));
	const qint64 first = w.playback.trackId();
	w.press(Qt::Key_Right, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.trackId() != first; }, 3000));
	w.press(Qt::Key_Down, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return std::abs(w.playback.volumeDb() + 3) < 0.01; }, 3000)) << w.playback.volumeDb();
	w.press(Qt::Key_S, Qt::ControlModifier);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.shuffleMode() == 1; }, 3000));
	w.playback.setShuffleMode(0);

	// Ctrl+M back to the full window, and from it to the mini player again.
	w.press(Qt::Key_M, Qt::ControlModifier);
	ASSERT_TRUE(full_shown());
	EXPECT_FALSE(w.desktop.mini());
	keys_to(w.window);
	w.press(Qt::Key_M, Qt::ControlModifier);
	ASSERT_TRUE(mini_shown());
	// Closed, it gives way to the full window; Arietta goes on.
	keys_to(w.mini);
	w.mini->close();
	ASSERT_TRUE(full_shown());
	EXPECT_TRUE(w.playback.playing());
	// Its own button back.
	w.desktop.setMini(true);
	ASSERT_TRUE(mini_shown());
	keys_to(w.mini);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: The full window"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	ASSERT_TRUE(full_shown());
	// The title goes to "now playing" in the full window.
	w.desktop.setMini(true);
	ASSERT_TRUE(mini_shown());
	keys_to(w.mini);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Now playing: ")); })) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	ASSERT_TRUE(full_shown());
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.window->property("place").toString() == QStringLiteral("now"); }, 2000)) << w.heading().toStdString();
	look.stop();
	EXPECT_FALSE(both) << "the full window and the mini player were shown at once";
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Arietta starts in whichever window was shown when it was left; the mini player's size and
// place are kept apart from the full window's. Kept above other windows only where the system lets
// a program ask for it (not here: the offscreen platform, as Wayland).
TEST(Window, TheMiniPlayerIsKeptBetweenStarts) {
	Music music("window-mini-kept");
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		Window w(music, QStringLiteral("albums"));
		ASSERT_NE(w.mini, nullptr) << joined(w.complaints).toStdString();
		w.press(Qt::Key_M, Qt::ControlModifier);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.mini->isVisible() && !w.window->isVisible(); }, 3000));
		w.mini->resize(520, 170);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.desktop.miniKept().value(QStringLiteral("width")).toInt() == 520; }, 3000)) << w.desktop.miniKept().value(QStringLiteral("width")).toInt();
		const QVariantMap kept = w.desktop.miniKept();
		EXPECT_EQ(kept.value(QStringLiteral("height")).toInt(), 170);
		// What main.cpp makes of it at the next start: that size, the full window's own as it was.
		EXPECT_EQ(window_start(kept, {QRect(0, 0, 1920, 1040)}, false, QSize(440, 150), QSize(360, 130)).size, QSize(520, 170));
		EXPECT_EQ(w.desktop.windowKept().value(QStringLiteral("width")).toInt(), 1280);
		EXPECT_FALSE(w.desktop.abovePossible());
		w.desktop.setMiniAbove(true);
		EXPECT_FALSE(w.mini->flags().testFlag(Qt::WindowStaysOnTopHint));
		w.desktop.setMiniAbove(false);
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
	{
		Window w(music, QStringLiteral("albums"), true);
		ASSERT_NE(w.mini, nullptr) << joined(w.complaints).toStdString();
		EXPECT_TRUE(w.mini->isVisible());
		EXPECT_FALSE(w.window->isVisible());
		w.press(Qt::Key_M, Qt::ControlModifier);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.window->isVisible() && !w.mini->isVisible(); }, 3000));
	}
	{
		Window w(music, QStringLiteral("albums"), true);
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		EXPECT_TRUE(w.window->isVisible());
		EXPECT_FALSE(w.mini->isVisible());
	}
}

// Whatever a click does can be done with the keys too: every MouseArea of the window is in
// Press.qml (which is reachable by Tab and pressed by Space and Enter) or says, in a comment
// right above it, which keys do what it does ("// keys: ...").
TEST(Window, EveryClickHasItsKeys) {
	QStringList bare;
	QDirIterator files(QStringLiteral(ARIETTA_SOURCE_DIR "/src/app/qml"), {QStringLiteral("*.qml")});
	while (files.hasNext()) {
		const QString path = files.next();
		if (path.endsWith(QStringLiteral("/Press.qml"))) continue;
		QFile f(path);
		ASSERT_TRUE(f.open(QIODevice::ReadOnly));
		const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
		for (int i = 0; i < lines.size(); ++i) {
			if (!lines[i].contains(QRegularExpression(QStringLiteral("\\bMouseArea\\s*\\{")))) continue;
			const bool said = (i > 0 && lines[i - 1].contains(QStringLiteral("// keys:"))) || lines[i].contains(QStringLiteral("// keys:"));
			if (!said) bare << QStringLiteral("%1:%2").arg(QFileInfo(path).fileName()).arg(i + 1);
		}
	}
	EXPECT_TRUE(bare.isEmpty()) << "a MouseArea without keys (use Press, or say which keys do the same):\n  " << joined(bare).toStdString();
}

// The folders: the ones inside are stops of Tab with Up and Down between them, Enter opens one,
// and in a folder of music the tracks follow.
TEST(Window, FoldersFromTheKeyboard) {
	Music music("window-folders");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("folders"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Folder ")); })) << w.focus().toStdString();
	// The top: the library's folder; inside it, the two albums' folders.
	for (int i = 0; i < 3 && !w.focus().contains(QStringLiteral("Key Album")); ++i) {
		w.press(Qt::Key_Return);
		w.settle(200);
		ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Folder ")); })) << w.focus().toStdString();
	}
	EXPECT_EQ(w.focus(), QStringLiteral("row: Folder Key Band - Key Album (2020)"));
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus(), QStringLiteral("row: Folder Other Band - Other Album (2021)"));
	w.press(Qt::Key_Up);
	EXPECT_EQ(w.focus(), QStringLiteral("row: Folder Key Band - Key Album (2020)"));
	w.press(Qt::Key_Return);
	w.settle(200);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: 1. First")); })) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.title() == QStringLiteral("First"); }, 5000));
	// Back goes up to the folder we came from, including when it was not the first.
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.focus().contains("Folder Key Band"); })) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folder().value("key").toString().contains("Other Band"); }));
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.focus().contains("Folder Other Band"); })) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	w.settle(200);
	// The way back up is a stop of Tab too.
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Up to ")); }, true)) << w.focus().toStdString();
}

namespace {

// Every text item's words, as they are shown.
QStringList shown_words(QQuickItem* item) {
	QStringList words;
	if (!item || !item->isVisible()) return words;
	const QVariant text = item->property("text");
	if (text.typeId() == QMetaType::QString && !text.toString().isEmpty()) words << text.toString();
	for (QQuickItem* child : item->childItems()) words << shown_words(child);
	return words;
}

}  // namespace

// Names typed for a CD are that disc's: they stay as typed when it is taken out or another goes in,
// and are not kept for another. Taken out, every field was emptied without a question; with
// another in the drive, "Keep" kept them as that disc's names.
TEST(Window, NamesTypedForACdAreThatDiscs) {
	Music music("window-cd-names");
	const cd_test::Disc one = cd_test::write_disc("window-cd-names-one", {{"One A", "", 500}, {"One B", "", 520}}, "First Disc", "Band");
	const cd_test::Disc two = cd_test::write_disc("window-cd-names-two", {{"Two A", "", 610}, {"Two B", "", 450}}, "Second Disc", "Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(one.cue.c_str()));
	Window w(music, QStringLiteral("disc:names"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.discs.lookNow();
	w.settle();
	const auto words = [&] { return shown_words(w.window->contentItem()).join(QStringLiteral(" | ")); };
	ASSERT_TRUE(words().contains(QStringLiteral("First Disc"))) << words().toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("field: Album"))) << w.focus().toStdString();
	w.press(Qt::Key_End);
	for (const char c : std::string(" Typed")) QTest::keyClick(w.target(), c);
	w.settle();
	ASSERT_TRUE(words().contains(QStringLiteral("First Disc Typed"))) << words().toStdString();
	// Taken out: what was typed stays, and says whose it is.
	qputenv("ARIETTA_CD_DRIVES", "");
	w.discs.lookNow();
	w.settle();
	EXPECT_TRUE(words().contains(QStringLiteral("First Disc Typed"))) << words().toStdString();
	EXPECT_TRUE(words().contains(QStringLiteral("The CD was taken out"))) << words().toStdString();
	// Another put in: still as typed, and never kept as its names.
	qputenv("ARIETTA_CD_DRIVES", QByteArray(two.cue.c_str()));
	w.discs.lookNow();
	w.settle();
	EXPECT_EQ(w.discs.title(), QStringLiteral("Second Disc"));
	EXPECT_TRUE(words().contains(QStringLiteral("First Disc Typed"))) << words().toStdString();
	EXPECT_TRUE(words().contains(QStringLiteral("Another CD is in the drive now"))) << words().toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Start with this disc"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle();
	EXPECT_TRUE(words().contains(QStringLiteral("Second Disc"))) << words().toStdString();
	EXPECT_FALSE(words().contains(QStringLiteral("Typed"))) << words().toStdString();
	EXPECT_EQ(w.discs.title(), QStringLiteral("Second Disc"));
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const std::string& cue : {one.cue, two.cue}) {
		fs::remove(cue);
		fs::remove(fs::path(cue).replace_extension(".bin"));
	}
}

// The window speaks the language chosen, at once; counted things are counted in English too.
TEST(Window, TheWindowSpeaksTheLanguageChosen) {
	Music music("window-language");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto words = [&] { return shown_words(w.window->contentItem()).join(QStringLiteral(" | ")); };
	EXPECT_TRUE(words().contains(QStringLiteral("2 albums"))) << words().toStdString();
	EXPECT_FALSE(words().contains(QStringLiteral("(s)"))) << words().toStdString();
	ASSERT_TRUE(Languages::available().contains(QStringLiteral("de")));
	w.languages.choose(QStringLiteral("de"));
	w.settle(200);
	EXPECT_EQ(w.languages.inUse(), QStringLiteral("de"));
	const QString albums = QCoreApplication::translate("Main", "Albums");
	EXPECT_NE(albums, QStringLiteral("Albums"));
	EXPECT_TRUE(words().contains(albums)) << words().toStdString();
	EXPECT_TRUE(words().contains(QCoreApplication::translate("AlbumsPage", "%n album(s)", "", 2))) << words().toStdString();
	EXPECT_EQ(Languages::locale().toString(44.1, 'f', 1), QStringLiteral("44,1"));     // numbers go as the words do
	// Words made in C++ are made again: the library's summary.
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.library.summary().contains(QCoreApplication::translate("LibraryStore", "%n album(s)", "", 2)); }, 2000))
	    << w.library.summary().toStdString();
	EXPECT_NE(QCoreApplication::translate("LibraryStore", "%n album(s)", "", 2), QStringLiteral("2 albums"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	w.languages.choose(QStringLiteral("en"));
	w.settle(200);
	EXPECT_TRUE(words().contains(QStringLiteral("Albums"))) << words().toStdString();
	EXPECT_EQ(Languages::locale().toString(44.1, 'f', 1), QStringLiteral("44.1"));
	EXPECT_EQ(Languages::resolve(QString(), {QStringLiteral("de-AT"), QStringLiteral("en-US")}), QStringLiteral("de"));
	EXPECT_EQ(Languages::resolve(QString(), {QStringLiteral("xx-YY")}), QStringLiteral("en"));
	EXPECT_EQ(Languages::resolve(QStringLiteral("de"), {QStringLiteral("en-US")}), QStringLiteral("de"));
}

// The settings are in four parts: one is shown at a time, chosen with the keys too, and the part
// last looked at is the one found again.
TEST(Window, TheSettingsInParts) {
	Music music("window-settings-parts");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:library"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Folders with music"))) << joined(words).toStdString();
	EXPECT_FALSE(words.contains(QStringLiteral("Equaliser")));
	EXPECT_FALSE(words.contains(QStringLiteral("The window")));
	ASSERT_TRUE(w.tab_to(QStringLiteral("page: Sound"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Equaliser"))) << joined(words).toStdString();
	EXPECT_TRUE(words.contains(QStringLiteral("ReplayGain: everything equally loud")));
	EXPECT_FALSE(words.contains(QStringLiteral("Folders with music")));
	EXPECT_FALSE(words.contains(QStringLiteral("Upsampling")));          // the output's part
	EXPECT_EQ(w.playback.setting(QStringLiteral("settingsTab")).toString(), QStringLiteral("sound"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Settings' fifth part says which Arietta this is: the version and commit, who makes it, the
// licence (its text built in), what it is made of with the versions in use, and where it keeps
// its things. Asked for on 2026-12-14: there was no word of the version or its maker in the
// window. "Copy these details" gives a report the version and the parts, and no path.
// The title bar and the window's edge take the colours of the look in use (frame_colours.h):
// what the window hands over at each change of the look, and the scheme KWin is given for them.
TEST(Window, TheFramesTakeTheColoursOfTheLook) {
	Music music("window-frames");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	EXPECT_TRUE(w.desktop.frameColours().system);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "chooseTheme", Q_ARG(QVariant, QStringLiteral("dark"))));
	w.settle(50);
	FrameColours f = w.desktop.frameColours();
	EXPECT_EQ(f.ground, QColor(QStringLiteral("#131316")));   // Theme.qml's night
	EXPECT_EQ(f.text, QColor(QStringLiteral("#F3EFE7")));     // paper
	EXPECT_EQ(f.quiet, QColor(QStringLiteral("#B3AEA4")));    // dim
	EXPECT_FALSE(f.light);
	EXPECT_FALSE(f.system);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "chooseTheme", Q_ARG(QVariant, QStringLiteral("light"))));
	w.settle(50);
	f = w.desktop.frameColours();
	EXPECT_EQ(f.ground, QColor(QStringLiteral("#F5F2EB")));
	EXPECT_EQ(f.text, QColor(QStringLiteral("#19191D")));
	EXPECT_TRUE(f.light);
	const QString scheme = kde_colour_scheme(f);
	EXPECT_TRUE(scheme.contains(QStringLiteral("[Colors:Header]\nBackgroundNormal=245,242,235\n"))) << scheme.toStdString();
	EXPECT_TRUE(scheme.contains(QStringLiteral("[Colors:Header][Inactive]\nBackgroundNormal=245,242,235\n"))) << scheme.toStdString();
	EXPECT_TRUE(scheme.contains(QStringLiteral("[WM]\nactiveBackground=245,242,235\n"))) << scheme.toStdString();
	EXPECT_TRUE(scheme.contains(QStringLiteral("\nactiveForeground=25,25,29\n"))) << scheme.toStdString();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "chooseTheme", Q_ARG(QVariant, QStringLiteral("system"))));
	w.settle(50);
	EXPECT_TRUE(w.desktop.frameColours().system);
}

TEST(Window, TheAboutPartSaysWhichAriettaThisIs) {
	Music music("window-about");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("page: About"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_EQ(w.playback.setting(QStringLiteral("settingsTab")).toString(), QStringLiteral("about"));
	const QStringList words = shown_words(w.window->contentItem());
	const QString version = QString::fromStdString(arietta::arietta_release());
	EXPECT_TRUE(std::any_of(words.begin(), words.end(), [&](const QString& word) { return word.startsWith(QStringLiteral("Version ") + version); }))
	    << joined(words).toStdString();
	// The maker's name stands in the signal colour, in one sentence with the rest.
	// (Theme.qml's signal: one red on the night ground, another on the light one.)
	EXPECT_TRUE(words.contains(QStringLiteral("By <font color=\"#ff5a36\">aposhtol</font> and Arietta's contributors"))
	            || words.contains(QStringLiteral("By <font color=\"#c9391a\">aposhtol</font> and Arietta's contributors")))
	    << joined(words).toStdString();
	EXPECT_TRUE(std::any_of(words.begin(), words.end(), [](const QString& word) { return word.contains(QStringLiteral("aposhtol@zohomail.eu")); }));
	EXPECT_TRUE(w.about.mailPage().startsWith(QStringLiteral("mailto:aposhtol@zohomail.eu?subject=Arietta%20") + w.about.version()));
	EXPECT_TRUE(words.contains(QStringLiteral("Qt")));
	EXPECT_TRUE(words.contains(QString::fromLatin1(qVersion())));
	EXPECT_TRUE(words.contains(QStringLiteral("FFmpeg")));
	EXPECT_TRUE(words.contains(QStringLiteral("TagLib")));
	EXPECT_TRUE(words.contains(QStringLiteral("public domain")));             // SQLite's
	EXPECT_FALSE(words.contains(QStringLiteral("Folders with music")));
	EXPECT_TRUE(w.about.licenceText().contains(QStringLiteral("GNU GENERAL PUBLIC LICENSE")));
	// The licence's text, opened by its button.
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Read the licence"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_TRUE(w.tab_to(QStringLiteral("field: The GNU General Public License"))) << w.focus().toStdString();
	// The details for a report.
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Copy the version")); })) << w.focus().toStdString();
	QGuiApplication::clipboard()->clear();
	w.press(Qt::Key_Space);
	w.settle(100);
	const QString details = QGuiApplication::clipboard()->text();
	EXPECT_TRUE(details.startsWith(QStringLiteral("Arietta ") + version)) << details.toStdString();
	EXPECT_TRUE(details.contains(QStringLiteral("\nQt ") + QString::fromLatin1(qVersion()) + QStringLiteral("\n"))) << details.toStdString();
	EXPECT_FALSE(details.contains(music.dir.generic_string().c_str())) << details.toStdString();
	EXPECT_FALSE(details.contains(QDir::homePath())) << details.toStdString();
	// Where things are kept: the library's folder and the state file's.
	bool library_place = false;
	for (const QVariant& v : w.about.places())
		if (v.toMap().value("what").toString() == QStringLiteral("library")) library_place = true;
	EXPECT_TRUE(library_place);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Taking a library folder out takes the ratings, counts and corrected names of its tracks with
// it, for good: it asks first, by a second press, and says what goes. One press used to do it.
TEST(Window, TakingAFolderOutAsksFirst) {
	Music music("window-take-out");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:library"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_EQ(w.library.folders().size(), 1);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Take out")); })) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_EQ(w.library.folders().size(), 1);                        // nothing gone yet
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("button: Really take it out?"))) << w.focus().toStdString();
	const QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Ratings, play counts and corrected names of its 3 tracks go with it.")))
	    << joined(words).toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_TRUE(w.library.folders().isEmpty());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// What needs a look in the library is counted under Settings, Library, and each count opens its
// list by the keys: here the albums without a picture, one of which opens from there.
TEST(Window, WhatNeedsALookOpensByTheKeys) {
	Music music("window-needs-a-look");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:library"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Needs a look"), Qt::CaseInsensitive)) << joined(words).toStdString();
	EXPECT_FALSE(words.contains(QStringLiteral("Key Album by Key Band")));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Show these: 2 albums have no picture")); })) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Key Album by Key Band"))) << joined(words).toStdString();
	EXPECT_TRUE(words.contains(QStringLiteral("Other Album by Other Band")));
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Fetch all missing pictures"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Fetch pictures"))) << w.focus().toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Cancel"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f == QStringLiteral("button: Open Key Album by Key Band"); })) << w.focus().toStdString();
	w.window->resize(2400, 1000);
	w.settle(100);
	ASSERT_TRUE(w.window->activeFocusItem());
	EXPECT_LT(w.window->activeFocusItem()->mapToScene(QPointF()).x(), 600);
	w.press(Qt::Key_Space);
	w.settle(200);
	EXPECT_EQ(w.library.album().value("title").toString(), QStringLiteral("Key Album"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A library folder the last scan could not reach offers to find it elsewhere; what is there is said
// beside it, and "Use this place" (by the keys) makes it the folder's place.
TEST(Window, AFolderThatCannotBeReachedIsFoundElsewhere) {
	Music music("window-elsewhere");
	qputenv("ARIETTA_CD_DRIVES", "");
	const fs::path old_place = music.dir / "music", new_place = music.dir / "moved";
	fs::rename(old_place, new_place);
	Window w(music, QStringLiteral("settings:library"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.library.rescan();
	w.library.waitForScan();
	w.settle(100);
	const QString old_folder = QString::fromStdString(old_place.generic_string()), new_folder = QString::fromStdString(new_place.generic_string());
	EXPECT_TRUE(w.tab_to([&](const QString& f) { return f == QStringLiteral("button: Find %1 elsewhere").arg(old_folder); })) << w.focus().toStdString();
	w.library.lookAtRelocation(old_folder, QUrl::fromLocalFile(new_folder));
	for (int i = 0; i < 200 && w.library.relocation().value("state").toString() != QStringLiteral("ready"); ++i) w.settle(25);
	ASSERT_EQ(w.library.relocation().value("state").toString(), QStringLiteral("ready"));
	w.settle(100);
	const QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("3 of 3 files match in %1.").arg(new_folder))) << joined(words).toStdString();
	ASSERT_TRUE(w.tab_to([&](const QString& f) { return f == QStringLiteral("button: Look for %1 at %2 from now on").arg(old_folder, new_folder); })) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_EQ(w.library.folders(), QStringList{new_folder});
	w.library.waitForScan();
	EXPECT_EQ(w.library.issues().value("unreachable").toInt(), 0);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The presets under Settings, Sound, by the keys alone: what is set kept under a name, the other
// one chosen, and each saying what it would change.
TEST(Window, PresetsAreKeptAndChosenByTheKeys) {
	Music music("window-presets");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:sound"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.setCrossfeed(2);
	ASSERT_TRUE(w.playback.keepPreset(QStringLiteral("Headphones")));
	w.playback.setCrossfeed(0);
	w.settle(100);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f == QStringLiteral("field: A name for what is set now"); }, false, 300)) << w.focus().toStdString();
	for (const char c : std::string("Loudspeakers")) QTest::keyClick(w.target(), c);
	w.press(Qt::Key_Return);
	w.settle(100);
	ASSERT_EQ(w.playback.presets().size(), 2);
	EXPECT_EQ(w.playback.presetName(), "Loudspeakers");
	const QStringList words = shown_words(w.window->contentItem());
	EXPECT_TRUE(words.contains(QStringLiteral("Would change: Crossfeed: off \u2192 medium."))) << joined(words).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Headphones"), true)) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_EQ(w.playback.crossfeed(), 2);
	EXPECT_EQ(w.playback.presetName(), "Headphones");
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Text fields have the usual menu: a ListenBrainz token copied from its page could not be pasted
// with the pointer (2026-12-07). By a right click, and by the menu key; what cannot be done now
// (cut and copy with nothing chosen) is passed by the keys. The field lies below what the page
// shows in this window: Tab scrolls it into view (it stayed under the bar, and the click with it).
TEST(Window, AFieldHasTheMenuToPasteInto) {
	Music music("window-paste");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.endsWith(QStringLiteral(": your user token")); })) << w.focus().toStdString();
	QQuickItem* field = w.window->activeFocusItem();
	ASSERT_NE(field, nullptr);
	QGuiApplication::clipboard()->setText(QStringLiteral("0123-token"));
	// The pointer: a right click on the field, then "Paste".
	const QPoint middle = field->mapToScene(QPointF(field->width() / 2, field->height() / 2)).toPoint();
	QTest::mouseClick(w.window, Qt::RightButton, Qt::NoModifier, middle);
	w.settle();
	QQuickItem* paste = nullptr;
	std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
		if (!item || paste) return;
		QAccessibleInterface* a = QAccessible::queryAccessibleInterface(item);
		if (item->isVisible() && a && a->isValid() && a->role() == QAccessible::MenuItem && a->text(QAccessible::Name) == QStringLiteral("Paste")) paste = item;
		for (QQuickItem* child : item->childItems()) look(child);
	};
	look(w.window->contentItem());
	if (!paste)
		for (QObject* o : w.window->findChildren<QQuickItem*>()) look(qobject_cast<QQuickItem*>(o));
	ASSERT_NE(paste, nullptr) << "no menu with Paste after a right click";
	QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, paste->mapToScene(QPointF(paste->width() / 2, paste->height() / 2)).toPoint());
	w.settle();
	EXPECT_EQ(field->property("text").toString(), QStringLiteral("0123-token"));
	// The keys: Ctrl+A chooses it all, the menu key opens the menu, and "Cut" takes it out.
	field->forceActiveFocus();
	w.press(Qt::Key_A, Qt::ControlModifier);
	w.press(Qt::Key_Menu);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Cut"));
	w.press(Qt::Key_Return);
	EXPECT_EQ(field->property("text").toString(), QString());
	EXPECT_EQ(QGuiApplication::clipboard()->text(), QStringLiteral("0123-token"));
	// With nothing chosen, the keys are on "Paste" at once (cut and copy cannot act).
	w.press(Qt::Key_Menu);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Paste"));
	w.press(Qt::Key_Return);
	EXPECT_EQ(field->property("text").toString(), QStringLiteral("0123-token"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// More contrast and larger text are chosen under Settings with the keys, and kept.
TEST(Window, MoreContrastAndLargerTextFromTheKeyboard) {
	Music music("window-contrast");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: More"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_EQ(w.playback.setting(QStringLiteral("contrast"), false).toBool(), true);
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Large"), true)) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_NEAR(w.playback.setting(QStringLiteral("textSize"), 1.0).toDouble(), 1.3, 0.001);
	// The size comes with a fresh start, which is offered beside it (a choice that seemed to do
	// nothing was the first word about it, 2026-12-07).
	EXPECT_TRUE(shown_words(w.window->contentItem()).contains(QStringLiteral("Arietta takes the new size when it starts again.")));
	EXPECT_TRUE(w.tab_to(QStringLiteral("button: Start again now"))) << w.focus().toStdString();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

namespace {

// The words of a qsTr() in QML source: the string literals joined by "+" after "qsTr(".
struct Marked {
	QString source;
	bool counted = false;      // qsTr(text, comment, n)
	int line = 0;
};
// The same for C++ with call "tr(": pieces next to each other are one text there.
std::vector<Marked> marked_words(const QString& code, const QString& call = QStringLiteral("qsTr(")) {
	std::vector<Marked> found;
	qsizetype at = 0;
	while ((at = code.indexOf(call, at)) >= 0) {
		if (at > 0 && (code[at - 1].isLetterOrNumber() || code[at - 1] == QLatin1Char('_'))) {      // str(, ptr(
			at += call.size();
			continue;
		}
		Marked m;
		m.line = int(code.left(at).count(QLatin1Char('\n'))) + 1;
		qsizetype i = at + call.size();
		const auto skip = [&] { while (i < code.size() && code[i].isSpace()) ++i; };
		bool more = true;
		while (more) {
			skip();
			if (i >= code.size() || code[i] != QLatin1Char('"')) break;
			for (++i; i < code.size() && code[i] != QLatin1Char('"'); ++i) {
				if (code[i] == QLatin1Char('\\') && i + 1 < code.size()) {
					const QChar e = code[++i];
					if (e == QLatin1Char('n')) m.source += QLatin1Char('\n');
					else if (e == QLatin1Char('u') && i + 4 < code.size()) { m.source += QChar(code.mid(i + 1, 4).toUShort(nullptr, 16)); i += 4; }
					else m.source += e;
				} else {
					m.source += code[i];
				}
			}
			++i;
			skip();
			more = i < code.size() && (code[i] == QLatin1Char('+') || code[i] == QLatin1Char('"'));
			if (more && code[i] == QLatin1Char('+')) ++i;
		}
		// After the text: a comment, then a number makes it counted.
		if (i < code.size() && code[i] == QLatin1Char(',')) {
			int depth = 0, commas = 1;
			for (qsizetype j = i + 1; j < code.size(); ++j) {
				const QChar c = code[j];
				if (c == QLatin1Char('"')) { for (++j; j < code.size() && code[j] != QLatin1Char('"'); ++j) if (code[j] == QLatin1Char('\\')) ++j; continue; }
				if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{')) ++depth;
				else if (c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}')) { if (depth-- == 0) break; }
				else if (c == QLatin1Char(',') && depth == 0) ++commas;
			}
			m.counted = commas >= 2;
		}
		if (!m.source.isEmpty()) found.push_back(m);
		at = i;
	}
	return found;
}

QSet<QString> placeholders(const QString& text) {
	QSet<QString> found;
	QRegularExpressionMatchIterator it = QRegularExpression(QStringLiteral("%(\\d|n)")).globalMatch(text);
	while (it.hasNext()) found.insert(it.next().captured(0));
	return found;
}

// What a translation file holds: (context, source) -> the translations (one, or one per form).
struct Translated {
	std::vector<QString> forms;
	bool finished = false;
};
std::map<std::pair<QString, QString>, Translated> read_ts(const QString& path) {
	std::map<std::pair<QString, QString>, Translated> found;
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) return found;
	QXmlStreamReader xml(&f);
	QString context, source;
	Translated t;
	while (!xml.atEnd()) {
		xml.readNext();
		if (!xml.isStartElement()) continue;
		if (xml.name() == QLatin1String("name")) context = xml.readElementText();
		else if (xml.name() == QLatin1String("source")) source = xml.readElementText();
		else if (xml.name() == QLatin1String("translation")) {
			t = {};
			t.finished = xml.attributes().value(QLatin1String("type")).isEmpty();
			// Either text, or <numerusform>s.
			QString text;
			while (!(xml.isEndElement() && xml.name() == QLatin1String("translation")) && !xml.atEnd()) {
				xml.readNext();
				if (xml.isCharacters()) text += xml.text();
				if (xml.isStartElement() && xml.name() == QLatin1String("numerusform")) t.forms.push_back(xml.readElementText());
			}
			if (t.forms.empty()) t.forms.push_back(text);
			found[{context, source}] = t;
		}
	}
	return found;
}

}  // namespace

// Every word of the window marked for translation has its German, kept up to date (`ninja
// update_translations`, then translate what is new), with the placeholders of the English.
// And every word the listener reads is marked: no bare text where a property shows words.
TEST(Window, EveryWordHasItsTranslation) {
	const auto german = read_ts(QStringLiteral(ARIETTA_SOURCE_DIR "/translations/arietta_de.ts"));
	const auto english = read_ts(QStringLiteral(ARIETTA_SOURCE_DIR "/translations/arietta_en.ts"));
	ASSERT_FALSE(german.empty());
	QStringList missing, wrong, bare;
	const QRegularExpression shown(QStringLiteral("\\b(text|name|hint|description|title|word|heading|label)\\s*:\\s*\"([^\"]*)\""));
	QDirIterator files(QStringLiteral(ARIETTA_SOURCE_DIR "/src/app/qml"), {QStringLiteral("*.qml")});
	while (files.hasNext()) {
		const QString path = files.next();
		const QString context = QFileInfo(path).completeBaseName();
		QFile f(path);
		ASSERT_TRUE(f.open(QIODevice::ReadOnly));
		const QString code = QString::fromUtf8(f.readAll());
		for (const Marked& m : marked_words(code)) {
			const QString where = QStringLiteral("%1:%2 \"%3\"").arg(context).arg(m.line).arg(m.source.left(60));
			const auto de = german.find({context, m.source});
			if (de == german.end() || !de->second.finished) { missing << where; continue; }
			for (std::size_t form = 0; form < de->second.forms.size(); ++form) {
				QSet<QString> want = placeholders(m.source);
				if (m.counted && form == 0) want.remove(QStringLiteral("%n"));       // "einmal" for one
				QSet<QString> got = placeholders(de->second.forms[form]);
				if (m.counted && form == 0) got.remove(QStringLiteral("%n"));
				if (got != want || de->second.forms[form].isEmpty()) wrong << where;
			}
			if (m.counted) {
				const auto en = english.find({context, m.source});
				if (en == english.end() || en->second.forms.size() != 2 || en->second.forms[1].isEmpty()) missing << where + QStringLiteral(" (English forms)");
			}
		}
		// On a line that shows words (a property for words, or what a button says it did), every
		// literal of words is marked: also the other side of a "? :".
		const QStringList lines = code.split(QLatin1Char('\n'));
		const QRegularExpression literal(QStringLiteral("\"((?:[^\"\\\\]|\\\\.)*)\""));
		for (int i = 0; i < lines.size(); ++i) {
			const QString& line = lines[i];
			if (line.trimmed().startsWith(QStringLiteral("//"))) continue;
			const bool said = line.contains(QStringLiteral("said("));
			if (!shown.match(line).hasMatch() && !line.contains(QRegularExpression(QStringLiteral("\\b(text|name|hint|description|title|word|heading|label)\\s*:"))) && !said) continue;
			QRegularExpressionMatchIterator it = literal.globalMatch(line);
			while (it.hasNext()) {
				const QRegularExpressionMatch m = it.next();
				const QString before = line.left(m.capturedStart()).trimmed();
				const QString word = m.captured(1);
				if (before.endsWith(QStringLiteral("qsTr(")) || before.endsWith(QStringLiteral("==")) || before.endsWith(QStringLiteral("!=")) || before.endsWith(QStringLiteral("===")))
					continue;
				// Not words: units, the name, a format of dates, the comment of a qsTr, a name for the
				// program (camelCase), and what an object holds under a key that is not shown (a rule, a value).
				static const QRegularExpression unit(QStringLiteral("^\\s*(k?Hz|dB|Q|ms|kbps|Arietta|yyyy-MM-dd)\\s*$"));
				static const QRegularExpression comment(QStringLiteral("qsTr\\(\"(?:[^\"\\\\]|\\\\.)*\"\\s*,$"));
				static const QRegularExpression program(QStringLiteral("^[a-z]+[A-Z][A-Za-z]*$"));
				static const QRegularExpression unshown(QStringLiteral("\\b(rule|value|entry|id|key|kind)\\s*:$"));
				if (unit.match(word).hasMatch() || comment.match(before).hasMatch() || program.match(word).hasMatch() || unshown.match(before).hasMatch())
					continue;
				const bool words = word.contains(QRegularExpression(QStringLiteral("[A-Za-z][a-z]")));
				const bool key = word.contains(QRegularExpression(QStringLiteral("^[a-z]+$")));      // "months", "kind": names for the program
				if (words && (!key || before.endsWith(QStringLiteral("said("))))
					bare << QStringLiteral("%1:%2 \"%3\"").arg(context).arg(i + 1).arg(word.left(60));
			}
		}
	}
	// The app's own messages in C++ (Playback::tr and the like): each in the German file, whatever
	// its class, finished and with its placeholders.
	std::map<QString, const Translated*> by_source;
	for (const auto& [key, t] : german) by_source[key.second] = &t;
	QDirIterator sources(QStringLiteral(ARIETTA_SOURCE_DIR "/src/app"), {QStringLiteral("*.cpp")});
	int messages = 0;
	while (sources.hasNext()) {
		const QString path = sources.next();
		QFile f(path);
		ASSERT_TRUE(f.open(QIODevice::ReadOnly));
		for (const Marked& m : marked_words(QString::fromUtf8(f.readAll()), QStringLiteral("tr("))) {
			++messages;
			const QString where = QStringLiteral("%1:%2 \"%3\"").arg(QFileInfo(path).fileName()).arg(m.line).arg(m.source.left(60));
			const auto de = by_source.find(m.source);
			if (de == by_source.end() || !de->second->finished) { missing << where; continue; }
			for (std::size_t form = 0; form < de->second->forms.size(); ++form) {
				QSet<QString> want = placeholders(m.source), got = placeholders(de->second->forms[form]);
				if (m.counted && form == 0) { want.remove(QStringLiteral("%n")); got.remove(QStringLiteral("%n")); }
				if (got != want || de->second->forms[form].isEmpty()) wrong << where;
			}
		}
	}
	EXPECT_GT(messages, 150) << "the C++ messages were not found";
	EXPECT_TRUE(missing.isEmpty()) << missing.size() << " without a German translation (ninja update_translations, then translate):\n  " << joined(missing).toStdString();
	EXPECT_TRUE(wrong.isEmpty()) << "translations whose placeholders are not the English text's:\n  " << joined(wrong).toStdString();
	EXPECT_TRUE(bare.isEmpty()) << "words not marked for translation (qsTr):\n  " << joined(bare).toStdString();
}

// Every other language (translations/arietta_XX.ts) has every text the German file has, finished,
// with the English text's placeholders in each of its forms.
TEST(Window, EveryLanguageHasEveryWord) {
	const auto german = read_ts(QStringLiteral(ARIETTA_SOURCE_DIR "/translations/arietta_de.ts"));
	ASSERT_FALSE(german.empty());
	int languages = 0;
	QDirIterator files(QStringLiteral(ARIETTA_SOURCE_DIR "/translations"), {QStringLiteral("arietta_*.ts")});
	while (files.hasNext()) {
		const QString path = files.next();
		const QString name = QFileInfo(path).completeBaseName();
		if (name == QStringLiteral("arietta_en") || name == QStringLiteral("arietta_de")) continue;
		++languages;
		const auto other = read_ts(path);
		QStringList missing, wrong;
		for (const auto& [key, de] : german) {
			const QString where = QStringLiteral("%1 \"%2\"").arg(key.first, key.second.left(60));
			const auto t = other.find(key);
			if (t == other.end() || !t->second.finished) { missing << where; continue; }
			const bool counted = key.second.contains(QStringLiteral("%n"));
			for (std::size_t form = 0; form < t->second.forms.size(); ++form) {
				QSet<QString> want = placeholders(key.second), got = placeholders(t->second.forms[form]);
				if (counted && form == 0) { want.remove(QStringLiteral("%n")); got.remove(QStringLiteral("%n")); }
				if (got != want || t->second.forms[form].isEmpty()) wrong << where;
			}
		}
		EXPECT_TRUE(missing.isEmpty()) << name.toStdString() << ": " << missing.size() << " without a translation:\n  " << joined(missing).toStdString();
		EXPECT_TRUE(wrong.isEmpty()) << name.toStdString() << ": placeholders not the English text's:\n  " << joined(wrong).toStdString();
	}
	EXPECT_GT(languages, 0);
}

TEST(Window, SettingsExplanationsAndSectionShortcuts) {
	Music music("window-settings-shortcuts");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:sound"));
	ASSERT_TRUE(w.window);
	const auto explained = [&] {
		return shown_words(w.window->contentItem()).contains("Off: every track plays at its own level, untouched.");
	};
	EXPECT_FALSE(explained());
	ASSERT_TRUE(w.tab_to("button: Explanations")) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_TRUE(explained());
	EXPECT_TRUE(w.playback.setting("settingsExplanations").toBool());
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.startsWith("choice: Jump to section"); }, true));
	w.press(Qt::Key_Space);
	w.press(Qt::Key_Down);
	w.press(Qt::Key_Return);
	w.settle(150);
	QQuickItem* section = w.window->activeFocusItem();
	ASSERT_TRUE(section);
	EXPECT_EQ(section->property("text").toString(), "De-emphasis: pre-emphasis undone");
	EXPECT_LT(section->mapToScene(QPointF()).y(), w.window->height() / 2);
	w.press(Qt::Key_F, Qt::ControlModifier);
	EXPECT_EQ(w.focus(), "field: Search settings");
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, SettingsSearchRevealsControlsAcrossTabs) {
	Music music("window-settings-search");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr);
	const auto find = [&](QString word, QString part) {
		ASSERT_TRUE(w.tab_to(QStringLiteral("field: Search settings"))) << w.focus().toStdString();
		w.target()->activeFocusItem()->setProperty("text", word);
		w.settle(100);
		w.press(Qt::Key_Return);
		w.settle(120);
		EXPECT_EQ(w.playback.setting("settingsTab").toString(), part);
	};
	find("crossfeed", "sound");
	find("backup", "library");
	find("language", "general");
	w.window->resize(900, 560);
	w.languages.choose(QStringLiteral("de"));
	w.settle(200);
	w.press(Qt::Key_F, Qt::ControlModifier);
	ASSERT_TRUE(w.target()->activeFocusItem());
	EXPECT_TRUE(w.focus().contains("Einstellungen durchsuchen")) << w.focus().toStdString();
	w.target()->activeFocusItem()->setProperty("text", "wiederherstellen");
	w.settle(100);
	w.press(Qt::Key_Return);
	w.settle(100);
	EXPECT_EQ(w.playback.setting("settingsTab").toString(), "library");
	EXPECT_TRUE(shown_words(w.window->contentItem()).contains("Sichern und wiederherstellen"));
	w.languages.choose(QStringLiteral("en"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, RelatedYearAndBackKeepTheAlbum) {
	Music music("window-related-year");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr);
	QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, w.library.albums()->value(0, "albumId")));
	w.settle();
	ASSERT_TRUE(w.tab_to([](const QString& name) { return name.endsWith("Year: 2020"); })) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.heading(), "Year: 2020");
	w.press(Qt::Key_Left, Qt::AltModifier);
	EXPECT_EQ(w.heading(), "Key Album");
	EXPECT_EQ(w.library.albumTracks()->count(), 2);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Asked for again and again on another player's board: own notes on albums and tracks, and a
// word before a playlist gets something it has already.
// On Windows the first start asks whether Arietta may tell of a new release; asked once, the
// answer kept as the setting, Escape a no.
TEST(Window, TheFirstStartAsksAboutNewReleases) {
	Music music("window-ask-releases");
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		Window w(music, QStringLiteral("albums"), false, true);
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.settle(300);
		QObject* question = w.window->findChild<QObject*>(QStringLiteral("releasesQuestion"));
		ASSERT_NE(question, nullptr);
		EXPECT_TRUE(question->property("opened").toBool());
		EXPECT_EQ(w.focus(), QStringLiteral("button: Yes, tell me"));
		w.press(Qt::Key_Space);
		w.settle(200);
		EXPECT_FALSE(question->property("opened").toBool());
		EXPECT_TRUE(w.releases.on());
		EXPECT_FALSE(w.releases.askFirst());
		EXPECT_TRUE(w.playback.setting(QStringLiteral("releasesAsked")).toBool());
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
	Music other("window-ask-releases-no");
	Window w(other, QStringLiteral("albums"), false, true);
	ASSERT_NE(w.window, nullptr);
	w.settle(300);
	QObject* question = w.window->findChild<QObject*>(QStringLiteral("releasesQuestion"));
	EXPECT_TRUE(question->property("opened").toBool());
	w.press(Qt::Key_Escape);
	w.settle(200);
	EXPECT_FALSE(question->property("opened").toBool());
	EXPECT_FALSE(w.releases.on());
	EXPECT_FALSE(w.releases.askFirst());
	// Not asked where the window is not told to (Linux, pictures).
	Music plain("window-ask-releases-not");
	Window p(plain, QStringLiteral("albums"));
	p.settle(300);
	EXPECT_FALSE(p.window->findChild<QObject*>(QStringLiteral("releasesQuestion"))->property("opened").toBool());
}

// The menu of a track's row offers a note on every page that lists tracks: it was only in the
// lists of an album, a folder and a search, not in the tracks table.
TEST(Window, EveryTracksMenuOffersANote) {
	Music music("window-note-menus");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: ")); })) << w.focus().toStdString();
	w.press(Qt::Key_Menu);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus().startsWith(QStringLiteral("menu item: ")); }, 3000)) << w.focus().toStdString();
	QStringList offered;
	for (int i = 0; i < 8; ++i) {
		offered << w.focus();
		w.press(Qt::Key_Down);
	}
	EXPECT_TRUE(offered.contains(QStringLiteral("menu item: Write a note…"))) << joined(offered).toStdString();
	w.press(Qt::Key_Escape);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

TEST(Window, NotesOnAlbumsAndTracksAndWhatAPlaylistHasAlready) {
	Music music("window-notes");
	qint64 album = 0;
	{
		arietta::Library library(music.db.toStdString());
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Key Album") album = a.id;
	}
	ASSERT_NE(album, 0);
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("album:%1").arg(album));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	const qint64 first = w.library.albumTracks()->value(0, "trackId").toLongLong();
	ASSERT_NE(first, 0);

	// The album's note, written in the editor and kept with Ctrl+Enter, is on the album's page.
	QObject* editor = w.window->findChild<QObject*>(QStringLiteral("noteEditor"));
	ASSERT_NE(editor, nullptr);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "editNote", Q_ARG(QVariant, QStringLiteral("album")), Q_ARG(QVariant, album), Q_ARG(QVariant, QStringLiteral("Key Album"))));
	w.settle(200);
	EXPECT_TRUE(editor->property("opened").toBool());
	QObject* words = w.window->findChild<QObject*>(QStringLiteral("noteWords"));
	auto type = [&](const char* text) {
		for (const char* c = text; *c; ++c) QTest::keyClick(w.target(), *c);
	};
	ASSERT_NE(words, nullptr);
	type("Bought at the fair");
	QTest::keyClick(w.target(), Qt::Key_Return);
	type("1994");
	QTest::keyClick(w.target(), Qt::Key_Return, Qt::ControlModifier);
	w.settle(200);
	EXPECT_FALSE(editor->property("opened").toBool());
	EXPECT_EQ(w.library.albumNote(album), QStringLiteral("Bought at the fair\n1994"));
	QObject* shown = w.window->findChild<QObject*>(QStringLiteral("albumNote"));
	ASSERT_NE(shown, nullptr);
	EXPECT_EQ(shown->property("text").toString(), QStringLiteral("Bought at the fair\n1994"));
	EXPECT_TRUE(shown->property("visible").toBool());

	// A track's note goes with its row; Escape in the editor keeps nothing.
	w.library.setTrackNote(first, QStringLiteral("The solo at 2:10"));
	EXPECT_EQ(w.library.albumTracks()->value(0, "note").toString(), QStringLiteral("The solo at 2:10"));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "editNote", Q_ARG(QVariant, QStringLiteral("track")), Q_ARG(QVariant, first), Q_ARG(QVariant, QStringLiteral("First"))));
	w.settle(200);
	EXPECT_EQ(words->property("text").toString(), QStringLiteral("The solo at 2:10"));
	type(" and more");
	QTest::keyClick(w.target(), Qt::Key_Escape);
	w.settle(200);
	EXPECT_EQ(w.library.trackNote(first), QStringLiteral("The solo at 2:10"));

	// The album into a playlist that has its first track: asked, and only the others added.
	const qint64 mine = w.library.newPlaylist(QStringLiteral("Mine"));
	w.library.addTracksToPlaylist(mine, {first});
	QObject* chooser = w.window->findChild<QObject*>(QStringLiteral("playlistChooser"));
	ASSERT_NE(chooser, nullptr);
	auto entries = [&] {
		arietta::Library library(music.db.toStdString());
		return library.playlist_entries(mine).size();
	};
	auto asked = [&] {
		QObject* words = w.window->findChild<QObject*>(QStringLiteral("alreadyThere"));
		return words && words->property("visible").toBool() ? words->property("text").toString() : QString();
	};
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "ask", Q_ARG(QVariant, QVariantList{}), Q_ARG(QVariant, album), Q_ARG(QVariant, false)));
	w.settle(200);
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "put", Q_ARG(QVariant, mine), Q_ARG(QVariant, QStringLiteral("Mine"))));
	w.settle(200);
	EXPECT_TRUE(asked().contains(QStringLiteral("“Mine” already"))) << asked().toStdString();
	EXPECT_TRUE(chooser->property("opened").toBool());
	EXPECT_EQ(entries(), 1u);                                     // nothing added while it asks
	QTest::keyClick(w.target(), Qt::Key_Space);                   // the first answer has the keys: only the others
	w.settle(200);
	EXPECT_FALSE(chooser->property("opened").toBool());
	EXPECT_EQ(entries(), 2u);

	// Now all of it is there: said so, and added again only if asked.
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "ask", Q_ARG(QVariant, QVariantList{}), Q_ARG(QVariant, album), Q_ARG(QVariant, false)));
	w.settle(200);
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "put", Q_ARG(QVariant, mine), Q_ARG(QVariant, QStringLiteral("Mine"))));
	w.settle(200);
	EXPECT_TRUE(asked().startsWith(QStringLiteral("All 2"))) << asked().toStdString();
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "putAll", Q_ARG(QVariant, mine), Q_ARG(QVariant, false)));
	w.settle(200);
	EXPECT_EQ(entries(), 4u);

	// Into a playlist that has none of it: no question.
	const qint64 other = w.library.newPlaylist(QStringLiteral("Other"));
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "ask", Q_ARG(QVariant, QVariantList{first}), Q_ARG(QVariant, 0), Q_ARG(QVariant, false)));
	w.settle(200);
	ASSERT_TRUE(QMetaObject::invokeMethod(chooser, "put", Q_ARG(QVariant, other), Q_ARG(QVariant, QStringLiteral("Other"))));
	w.settle(200);
	EXPECT_FALSE(chooser->property("opened").toBool());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}
