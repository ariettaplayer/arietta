// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The window itself, as the program shows it: loaded here with everything its pages use, its
// keys pressed as a keyboard would press them, and what a screen reader would be told read back.
// Nothing here makes sound (the output is none) or goes on the network (every address leads
// nowhere), and no drive is looked at.
#include "app/profiles.h"
#include <gtest/gtest.h>

#include <fstream>

#include <QQuickItemGrabResult>
#include <QSignalSpy>
#include <QMenu>
#include <QAccessible>
#include <QClipboard>
#include <QGuiApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>
#include <QStyleHints>
#include <QUrl>
#include <QXmlStreamReader>
#include <map>
#include <numbers>
#include <set>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QRegularExpression>
#include <QTest>
#include <QTimer>
#include <QElapsedTimer>
#include <QtQml/qqmlextensionplugin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <functional>
#include <thread>

#include "app/cover_colour.h"
#include "app/cover_provider.h"
#include "app/desktop.h"
#include "app/sound_art.h"
#include "app/stereo_art.h"
#include "app/window_place.h"
#include "app/discs.h"
#include "app/ripper.h"
#include "cd_test_image.h"
#include "sacd_test_image.h"
#include "tag_test_files.h"
#ifdef ARIETTA_FAKE_ALSA_PLUGIN
#include "fake_alsa_device.h"
#endif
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
#include "fake_renderer.h"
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
	const bool sounds;                     // its tracks are noise, each its own (played into nothing here); else silence, which no signature is sure of
	explicit Music(const std::string& name, bool with_sound = false) : sounds(with_sound) {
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
		test_files::Bytes pcm((size_t)(seconds * 8000) * 2, 0);
		if (sounds) {
			uint32_t noise = (uint32_t)std::hash<std::string>{}(inside) | 1;
			for (uint8_t& b : pcm) b = (uint8_t)((noise = noise * 1664525u + 1013904223u) >> 24);
		}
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
	// `covers`: albums have their pictures (of a library whose files have some).
	// `ask_releases`: the window asks whether to look for new releases, as on Windows (main.cpp).
	Window(const Music& music, const QString& page, bool as_left = false, bool ask_releases = false, bool covers = false)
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
		if (covers) engine.addImageProvider(QStringLiteral("cover"), new CoverProvider(music.db.toStdString(), QString()));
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

// A server of one's own (servers.h) with an album of two songs and an artist, kept in the state file.
void keep_a_server(FakeCatalogue& server, const Music& music) {
	server.answer = [](const QString& path) -> std::pair<int, QByteArray> {
		const QByteArray album = R"({"id": "al-1", "name": "Server Album", "artist": "Server Band", "year": 2021, "songCount": 1, "coverArt": "co-1"})";
		const QByteArray songs = R"([{"id": "so-1", "title": "Server Song", "artist": "Server Band", "album": "Server Album", "albumId": "al-1", "track": 1, "duration": 61, "suffix": "flac"},
		                             {"id": "so-2", "title": "Server Second", "artist": "Server Band", "album": "Server Album", "albumId": "al-1", "track": 2, "duration": 62, "suffix": "flac"}])";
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
	}}

}  // namespace

// Every page loads without a complaint from QML, and everything on it that can be pressed, set
// or typed into says what it is to a screen reader.
TEST(Window, EveryPageSaysWhatCanBeDoneOnIt) {
	Music music("window-pages");
	qputenv("ARIETTA_CD_DRIVES", "");
	// A server of one's own (servers.h), kept, with an album, an artist and a song.
	FakeCatalogue server;
	keep_a_server(server, music);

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
// A name another playlist has is refused with a word, and stays typed.
TEST(Window, APlaylistsNameThatIsTakenIsSaid) {
	Music music("window-name-taken");
	int64_t mine = 0;
	{
		arietta::Library library(music.db.toStdString());
		library.add_playlist("Taken");
		mine = library.add_playlist("Mine");
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("playlist:%1").arg(mine));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	QQuickItem* said = w.window->findChild<QQuickItem*>(QStringLiteral("nameTaken"));
	ASSERT_NE(said, nullptr);
	EXPECT_FALSE(said->isVisible());
	QQuickItem* field = nullptr;
	std::vector<QQuickItem*> all{w.window->contentItem()};
	for (size_t i = 0; i < all.size(); ++i) {
		if (all[i]->isVisible() && all[i]->property("hint").toString() == QStringLiteral("Another name")) field = all[i];
		for (QQuickItem* child : all[i]->childItems()) all.push_back(child);
	}
	ASSERT_NE(field, nullptr);
	for (QQuickItem* child : field->childItems())
		if (child->inherits("QQuickTextInput")) child->forceActiveFocus();
	const auto type = [&](const char* text) {
		for (const char* c = text; *c; ++c) QTest::keyClick(w.window, *c);
		QTest::keyClick(w.window, Qt::Key_Return);
		w.settle(100);
	};
	type("taken");
	EXPECT_TRUE(said->isVisible());
	type("!");                                                      // "taken!" is another name
	EXPECT_FALSE(said->isVisible());
	arietta::Library library(music.db.toStdString());
	EXPECT_EQ(library.find_playlist("taken!"), mine);
}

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

// Another output chosen in the bar while the equaliser's changes are not kept: they belong to the
// output that is left, and were gone without a word.
TEST(Window, AnotherOutputAsksAboutAnEqualiserNotKept) {
	Music music("window-output-eq");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.newEq(QStringLiteral("Mine"));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openEq"));
	w.settle(200);
	w.playback.setEqBand(0, QStringLiteral("bell"), 500, -6, 1.0, true);
	ASSERT_TRUE(w.playback.eqUnkept());
	QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
	QObject* bar = w.window->findChild<QObject*>(QStringLiteral("nowBar"));
	ASSERT_NE(question, nullptr);
	ASSERT_NE(bar, nullptr);
	const QString before = w.playback.outputId();
	ASSERT_TRUE(QMetaObject::invokeMethod(bar, "outputAsked", Q_ARG(QString, QStringLiteral("none")), Q_ARG(QString, QStringLiteral("other"))));
	w.settle(200);
	EXPECT_TRUE(question->property("opened").toBool());
	EXPECT_EQ(w.playback.outputId(), before);
	ASSERT_TRUE(QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, true)));
	w.settle(200);
	EXPECT_EQ(w.playback.outputId(), QStringLiteral("other"));
	w.playback.chooseOutput(QStringLiteral("none"), before);
	EXPECT_FALSE(w.playback.eqUnkept());
	EXPECT_DOUBLE_EQ(w.playback.eqBands()->value(0, "gain").toDouble(), -6);     // kept, with the output it was made for
}

// Started with the session, Arietta may be there before the panel's tray is: it is looked for again.
// And the menu's words change with the language.
TEST(Window, TheTrayIsLookedForAgainAndSpeaksTheLanguageChosen) {
	Music music("window-tray");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	bool there = false;
	w.desktop.askForTray([&] { return there; }, 50);
	w.desktop.setTray(true);
	w.settle(200);
	EXPECT_EQ(w.desktop.trayMenu(), nullptr);
	there = true;
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.desktop.trayMenu() != nullptr; }, 2000));
	const auto words = [&] {
		QStringList all;
		for (const QAction* a : w.desktop.trayMenu()->actions())
			if (!a->isSeparator()) all << a->text();
		return all.join(QStringLiteral(" | "));
	};
	EXPECT_EQ(words(), QStringLiteral("Play | Next | Previous | Show Arietta | Mini player | Quit"));
	w.languages.choose(QStringLiteral("de"));
	w.settle(100);
	for (const char* word : {"Play", "Next", "Previous", "Show Arietta", "Mini player", "Quit"}) {
		const QString now = QCoreApplication::translate("Desktop", word);
		EXPECT_NE(now, QLatin1String(word));
		EXPECT_TRUE(words().split(QStringLiteral(" | ")).contains(now)) << word << ": " << words().toStdString();
	}
	w.languages.choose(QStringLiteral("en"));
	w.desktop.setTray(false);
	EXPECT_EQ(w.desktop.trayMenu(), nullptr);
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
	ASSERT_TRUE(w.tab_to(QStringLiteral("field: Filter 1, level in dB"))) << w.focus().toStdString();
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

// Whether a button of this name is there for a screen reader (and so on the page).
bool button_shown(Window& w, const QString& button) {
	bool found = false;
	std::function<void(QAccessibleInterface*, int)> walk = [&](QAccessibleInterface* node, int depth) {
		if (found || !node || !node->isValid() || depth > 80 || node->state().invisible) return;
		if (node->role() == QAccessible::Button && node->text(QAccessible::Name) == button) found = true;
		for (int i = 0; i < node->childCount(); ++i) walk(node->child(i), depth + 1);
	};
	walk(QAccessible::queryAccessibleInterface(w.target()), 0);
	return found;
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
	const auto shown = [&](const QString& button) { return button_shown(w, button); };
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

// The bar for several chosen rows leaves the rows their room in a small window: what is done less often is
// under "More…" there. (In German it took four lines of a window that shows six rows.)
TEST(Window, TheBarForSeveralChosenIsShortInASmallWindow) {
	Music music("window-many-small");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks:chosen"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.window->resize(1280, 800);
	w.settle(300);
	EXPECT_TRUE(button_shown(w, QStringLiteral("Rate…")));
	EXPECT_FALSE(button_shown(w, QStringLiteral("More…")));
	w.window->resize(900, 560);
	w.settle(200);
	EXPECT_TRUE(button_shown(w, QStringLiteral("Add to the queue")));
	EXPECT_FALSE(button_shown(w, QStringLiteral("Rate…")));
	EXPECT_TRUE(button_shown(w, QStringLiteral("Choose none")));
	// Its menu has the rest, and does it for all that are chosen.
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: More…"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus() == QStringLiteral("menu item: Add to a playlist…"); }, 3000)) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus(), QStringLiteral("menu item: Rate…"));
	w.press(Qt::Key_Return);
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.focus() == QStringLiteral("menu item: Rated 5 of 5"); }, 3000)) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	const auto rated = [&] {
		const QVariantList all = w.library.tracks()->values(QStringLiteral("rating"));
		return std::count_if(all.begin(), all.end(), [](const QVariant& r) { return r.toInt() == 10; });
	};
	EXPECT_TRUE(QTest::qWaitFor([&] { return rated() == 2; }, 3000)) << rated();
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
// A window drawn larger bit by bit asks for its covers again only where they need the next of the kept sizes: asked for
// at each width, they were gone while the edge was dragged.
TEST(Window, CoversAreNotAskedForAgainAtEveryWidth) {
	Music music("window-covers");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	std::vector<std::unique_ptr<QSignalSpy>> asked;
	double side = 0;
	const std::function<void(QQuickItem*)> look = [&](QQuickItem* at) {
		for (QQuickItem* i : at->childItems()) {
			if (i->inherits("QQuickImage") && i->isVisible() && QByteArray(at->metaObject()->className()).startsWith("Cover")) {
				asked.push_back(std::make_unique<QSignalSpy>(i, SIGNAL(sourceSizeChanged())));
				side = std::max(side, i->width());
			}
			look(i);
		}
	};
	look(w.window->contentItem());
	ASSERT_FALSE(asked.empty());
	ASSERT_GT(side, 100);
	const QSize was = w.window->size();
	for (int step = 1; step <= 10; ++step) {
		w.window->resize(was.width() + 4 * step, was.height());
		w.settle(20);
	}
	int again = 0;
	for (const auto& a : asked) again += (int)a->count();
	EXPECT_EQ(again, 0) << "of " << asked.size() << " covers, the largest " << side << " wide";
}

// Every item below that one, as they are drawn. (What a Loader made is nobody's child otherwise.)
std::vector<QQuickItem*> all_in(QQuickItem* top) {
	std::vector<QQuickItem*> all{top};
	for (size_t i = 0; i < all.size(); ++i)
		for (QQuickItem* child : all[i]->childItems()) all.push_back(child);
	return all;
}

// Whether the pictures may flash is asked once, before anything moves, and holds for all of them, here and in the window of
// their own; a button on every picture changes it, and says what a press does.
TEST(Window, ItIsAskedFirstWhetherThePicturesMayFlash) {
	Music music("window-flicker");
	{
		Window w(music, QString());
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		const auto seen = [&](const char* name) -> QQuickItem* {
			for (QWindow* window : QGuiApplication::allWindows())
				if (auto* q = qobject_cast<QQuickWindow*>(window); q && q->isVisible())
					for (QQuickItem* i : all_in(q->contentItem()))
						if (i->isVisible() && i->objectName() == QLatin1String(name)) return i;
			return nullptr;
		};
		SoundPictures* sound = w.playback.sound();
		w.playback.setSetting(QStringLiteral("visual"), 11);
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
		w.settle(200);
		ASSERT_NE(seen("paceQuestion"), nullptr);
		EXPECT_EQ(seen("paceSwitch"), nullptr);
		EXPECT_FALSE(w.playback.tap()->wanted()) << "nothing moves yet";
		EXPECT_TRUE(sound->calm());
		w.press(Qt::Key_3);                                            // (another picture answers nothing)
		EXPECT_NE(seen("paceQuestion"), nullptr);
		EXPECT_EQ(w.playback.setting(QStringLiteral("flicker")).toString(), QString());
		// In the window of its own too, which is as small as it can be.
		ASSERT_TRUE(QMetaObject::invokeMethod(seen("popVisual"), "clicked"));
		auto* floating = w.window->findChild<QQuickWindow*>(QStringLiteral("floatingVisual"));
		ASSERT_TRUE(floating && floating->isVisible());
		floating->resize(320, 180);
		w.settle(200);
		EXPECT_FALSE(w.playback.tap()->wanted());
		for (const char* name : {"livelyAnswer", "calmAnswer"}) {
			QQuickItem* answer = seen(name);
			ASSERT_NE(answer, nullptr);
			EXPECT_EQ(answer->window(), floating);
			const QRectF place = answer->mapRectToScene(QRectF(0, 0, answer->width(), answer->height()));
			EXPECT_TRUE(QRectF(0, 0, 320, 180).contains(place)) << name << " at " << place.y();
		}
		ASSERT_TRUE(QMetaObject::invokeMethod(seen("livelyAnswer"), "clicked"));
		EXPECT_EQ(seen("paceQuestion"), nullptr);
		EXPECT_FALSE(sound->calm());
		EXPECT_EQ(w.playback.setting(QStringLiteral("flicker")).toString(), QStringLiteral("fast"));
		EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.tap()->wanted(); }, 1200));
		EXPECT_EQ(seen("paceSwitch"), nullptr) << "the picture is all there is in its own window";
		// There, and on the whole screen, K does it: calm at once, lively only after it was asked.
		floating->requestActivate();
		ASSERT_TRUE(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == floating; }));
		QTest::keyClick(floating, Qt::Key_K);
		EXPECT_TRUE(sound->calm());
		EXPECT_EQ(seen("paceQuestion"), nullptr);
		EXPECT_EQ(w.playback.setting(QStringLiteral("flicker")).toString(), QStringLiteral("calm"));
		QTest::keyClick(floating, Qt::Key_K);
		EXPECT_TRUE(sound->calm());
		ASSERT_NE(seen("paceQuestion"), nullptr);
		EXPECT_EQ(w.playback.setting(QStringLiteral("flicker")).toString(), QStringLiteral("calm")) << "kept until it is answered";
		ASSERT_TRUE(QMetaObject::invokeMethod(seen("livelyAnswer"), "clicked"));
		EXPECT_FALSE(sound->calm());
		w.window->requestActivate();
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
		w.settle(200);
		EXPECT_EQ(seen("paceQuestion"), nullptr) << "answered there, answered here";
		for (int picture = 0; picture < 16; ++picture, w.press(Qt::Key_Right)) {
			const QQuickItem *button = seen("paceSwitch"), *screen = seen("visualScreen");
			ASSERT_TRUE(button && screen);
			EXPECT_EQ(button->property("text").toString(), QStringLiteral("Calm"));
			EXPECT_LE(button->mapToScene({0, button->height()}).y(), screen->mapToScene({0, 0}).y()) << "it covers nothing of the picture";
		}
		w.press(Qt::Key_X);
		ASSERT_TRUE(QTest::qWaitFor([&] { return seen("paceSwitch") != nullptr; }));
		const auto scope = [&]() -> QQuickItem* {
			for (QQuickItem* i : w.window->findChildren<QQuickItem*>())
				if (QByteArray(i->metaObject()->className()).startsWith("Vectorscope") && i->isVisible()) return i;
			return nullptr;
		};
		ASSERT_NE(scope(), nullptr);
		EXPECT_FALSE(scope()->property("calm").toBool());
		ASSERT_TRUE(QMetaObject::invokeMethod(seen("paceSwitch"), "clicked"));
		EXPECT_TRUE(sound->calm());
		EXPECT_TRUE(scope()->property("calm").toBool());
		EXPECT_EQ(seen("paceSwitch")->property("text").toString(), QStringLiteral("Lively (may flash)"));
		EXPECT_EQ(w.playback.setting(QStringLiteral("flicker")).toString(), QStringLiteral("calm"));
		w.press(Qt::Key_F);
		w.settle(100);
		EXPECT_EQ(seen("paceSwitch"), nullptr) << "nothing but the picture on the whole screen";
		w.press(Qt::Key_K);
		ASSERT_NE(seen("paceQuestion"), nullptr);
		ASSERT_TRUE(QMetaObject::invokeMethod(seen("livelyAnswer"), "clicked"));
		w.press(Qt::Key_K);
		EXPECT_TRUE(sound->calm());
		w.press(Qt::Key_Escape);
		w.settle(100);
		// Its words are whole where there is room, one word where there is little, and never at the cost of what else is there.
		for (const char* language : {"en", "de", "hr"})
			for (const int wide : {900, 1100, 1400}) {
				w.languages.choose(QString::fromLatin1(language));
				w.window->resize(wide, 640);
				w.settle(100);
				const QQuickItem* button = seen("paceSwitch");
				ASSERT_NE(button, nullptr);
				const QString whole = QCoreApplication::translate("Main", "Lively (may flash)"), said = button->property("text").toString();
				EXPECT_TRUE(said == whole || said == QCoreApplication::translate("Main", "Lively")) << said.toStdString();
				if (wide == 1400) EXPECT_EQ(said, whole);
				EXPECT_GE(button->width(), button->implicitWidth() - 0.5) << language << " at " << wide;
				EXPECT_LE(button->mapToScene({button->width(), 0}).x(), seen("popVisual")->mapToScene({0, 0}).x()) << language << " at " << wide;
			}
		w.languages.choose(QStringLiteral("en"));
		EXPECT_EQ(joined(w.complaints).toStdString(), "");
	}
}

// The words and numbers on a picture never lie over one another, however small it is: in the window and in one of its own.
TEST(Window, TheWordsOnAPictureKeepClearOfEachOther) {
	Music music("window-picture-words");
	Window w(music, QString());
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
	w.playback.playAlbum(1);
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.sound()->property("silent").toBool(); }));
	w.settle(200);
	w.playback.togglePause();
	size_t most = 0;
	const auto look = [&](QQuickWindow* window, std::initializer_list<QSize> sizes) {
		for (const QSize& size : sizes) {
			window->resize(size);
			for (int picture = 0; picture < 16; ++picture) {
				w.settle(200);
				std::vector<std::pair<QString, QRectF>> words;
				for (QQuickItem* i : all_in(window->contentItem())) {
					const QString text = i->property("text").toString();
					if (!i->isVisible() || !i->inherits("QQuickText") || text.trimmed().isEmpty()) continue;
					// (On the picture, not on a button or in a list beside it; and not of the last one, which goes over into this.)
					bool under = false, gone = false;
					double shown = 1;
					for (QQuickItem* p = i; p; p = p->parentItem())
						under = under || p->objectName() == QStringLiteral("visualScreen"), shown *= p->opacity(), gone = gone || (p->property("saved").isValid() && p->opacity() < 0.5);
					const double wide = i->property("contentWidth").toDouble(), high = i->property("contentHeight").toDouble();
					const int across = i->property("horizontalAlignment").toInt(), down = i->property("verticalAlignment").toInt();
					const double x = across & Qt::AlignRight ? 1 : across & Qt::AlignHCenter ? 0.5 : 0, y = down & Qt::AlignBottom ? 1 : down & Qt::AlignVCenter ? 0.5 : 0;
					if (under && !gone && shown > 0.05) words.emplace_back(text, i->mapRectToScene(QRectF((i->width() - wide) * x, (i->height() - high) * y, wide, high)).adjusted(1, high * 0.12, -1, -high * 0.12));
				}
				most = std::max(most, words.size());
				for (size_t a = 0; a < words.size(); ++a)
					for (size_t b = 0; b < a; ++b)
						EXPECT_FALSE(words[a].second.intersects(words[b].second))
							<< "picture " << w.playback.setting(QStringLiteral("visual")).toInt() << " at " << size.width() << " x " << size.height() << ": \"" << words[a].first.toStdString() << "\" and \""
							<< words[b].first.toStdString() << "\"";
				QTest::keyClick(window, Qt::Key_Right);
			}
		}
	};
	look(w.window, {QSize(1280, 800), QSize(900, 560)});
	w.window->setProperty("detached", true);
	w.settle(200);
	auto* floating = w.window->findChild<QQuickWindow*>(QStringLiteral("floatingVisual"));
	ASSERT_TRUE(floating && floating->isVisible());
	look(floating, {QSize(560, 315), QSize(576, 324), floating->minimumSize()});
	EXPECT_GT(most, 12) << "there were pictures with words to look at";
}

// What is said at the foot of the window (a CD in the drive, for one) comes and goes: a picture to the music
// would jump to another size both times, so it lies over that; other pages give it room.
TEST(Window, APictureStaysAsItIsWhenSomethingIsSaid) {
	Music music("window-said");
	Window w(music, QString());
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto* pages = w.window->findChild<QQuickItem*>(QStringLiteral("pages"));
	const auto* said = w.window->findChild<QQuickItem*>(QStringLiteral("said"));
	ASSERT_NE(pages, nullptr);
	ASSERT_NE(said, nullptr);
	w.playback.setSetting(QStringLiteral("visual"), 8);
	w.playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));
	for (const bool picture : {true, false}) {
		SCOPED_TRACE(picture ? "visuals" : "albums");
		w.playback.dismissMessage();
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, picture ? QStringLiteral("visuals") : QStringLiteral("albums"))));
		ASSERT_TRUE(QTest::qWaitFor([&] { return !said->isVisible(); }, 2000));
		w.settle(100);
		const double before = pages->height();
		w.playback.noteForListener(QStringLiteral("A CD is in the drive."));
		ASSERT_TRUE(QTest::qWaitFor([&] { return said->isVisible() && said->height() > 10; }, 2000));
		w.settle(100);
		if (picture) {
			EXPECT_EQ(pages->height(), before);
		}
		else EXPECT_NEAR(pages->height(), before - said->height(), 1);
		EXPECT_NEAR(said->mapToScene({0, said->height()}).y(), pages->mapToScene({0, 0}).y() + before, 1) << "at the foot of the page";
		w.playback.dismissMessage();
		w.settle(100);
		EXPECT_EQ(pages->height(), before);
	}
}

TEST(Window, TheVisualsAreChosenByTheKeys) {
	Music music("window-visuals");
	Window w(music, QString());
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	w.playback.setSetting(QStringLiteral("visual"), 23);   // retired Wormhole
	w.playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));    // (what is asked first has a test of its own)
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
	w.settle(200);
	EXPECT_EQ(w.heading(), QStringLiteral("Visuals"));
	EXPECT_TRUE(w.playback.tap()->wanted()) << "the page looks";
	w.window->hide();
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.tap()->wanted(); }, 1200));
	w.window->show();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.tap()->wanted(); }, 1200));
	const QStringList words = shown_words(w.window->contentItem());
	qsizetype after = -1;
	for (const char* name : {"Oscilloscope", "Spectral landscape", "Spectrum bars", "VU meters", "Levels", "Spectrogram", "Resonance", "Arietta",
	                         "Album", "Vinyl", "Vectorscope", "Soundstage", "Constellation", "Neon Harbour", "Neon Boulevard"}) {
		const qsizetype at = words.indexOf(QString::fromUtf8(name), after + 1);
		EXPECT_GT(at, after) << name << " is not where it belongs";
		after = std::max(after, at);
	}
	for (const char* name : {"Pop out", "Whole screen"}) EXPECT_TRUE(words.contains(QString::fromUtf8(name))) << name;
	for (const char* name : {"Magnetic field", "Ink", "Aurora", "Wormhole", "Black hole", "Spectrum", "Liquid metal", "Cymatics", "Oscilloscope art", "Audio DNA"})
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
	// The figures are the first nine buttons, in their order.
	for (const auto& [key, id] : {std::pair{Qt::Key_6, 7}, {Qt::Key_7, 17}, {Qt::Key_8, 5}, {Qt::Key_9, 6}, {Qt::Key_B, 32}, {Qt::Key_9, 6}}) {
		w.press(key);
		EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), id);
	}
	ASSERT_TRUE(QTest::qWaitFor([&] { return experiments() == 0; }, 1200));
	w.press(Qt::Key_L);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 11);
	EXPECT_EQ(experiments(), 1);
	w.press(Qt::Key_G);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 11) << "retired key";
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
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 32) << "round to the last";
	w.press(Qt::Key_D);
	EXPECT_EQ(w.playback.setting(QStringLiteral("visual")).toInt(), 32) << "retired key";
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

// The meters of glass (VuMeters.qml), drawn on a graphics card only: their needles stand at the figure that is read, whatever the
// size, and their lamps light at a jump to full scale and never because it is loud. (The meter there is without a card does the same.)
TEST(Window, TheNeedlesPointAtWhatIsReadAndTheLampLightsAtPeaks) {
	QQmlEngine engine;
	QQmlComponent component(&engine, "Arietta", "VuMeters");
	const std::unique_ptr<QQuickItem> meters(qobject_cast<QQuickItem*>(component.create()));
	ASSERT_NE(meters, nullptr) << component.errorString().toStdString();
	meters->setSize({1288, 725});
	const auto needles = [&] {
		QList<QQuickItem*> found;
		for (auto* child : meters->childItems())
			if (child->objectName() == QLatin1String("vuNeedle")) found << child;
		return found;
	}();
	ASSERT_EQ(needles.size(), 2);
	const auto read = [&](double left, double right, double peak_left = -20, double peak_right = -20) {
		meters->setProperty("peaks", QVariant::fromValue(QList<qreal>{peak_left, peak_right}));
		meters->setProperty("values", QVariant::fromValue(QList<qreal>{left, right}));
	};
	const auto degrees = [&](int which) { return needles[which]->property("angle").toDouble() * 180 / std::numbers::pi; };
	// Linear in voltage from -20 VU, fifty degrees left of upright, to +3, as far right of it.
	read(-20, 3);
	EXPECT_NEAR(degrees(0), -50, 0.01);
	EXPECT_NEAR(degrees(1), 50, 0.01);
	read(0, 20 * std::log10(0.5));
	EXPECT_NEAR(degrees(0), 18.574, 0.01);
	EXPECT_NEAR(degrees(1), -50 + 0.4 / (std::pow(10, 0.15) - 0.1) * 100, 0.01);
	read(-90, 12);
	EXPECT_NEAR(degrees(0), -52, 0.7) << "at its pin";
	EXPECT_NEAR(degrees(1), 52, 0.01) << "at its pin";
	// Each figure is where the needle points at it, on both meters.
	const std::function<void(QQuickItem*, QList<QQuickItem*>&)> words = [&](QQuickItem* item, QList<QQuickItem*>& found) {
		if (item->property("text").isValid() && item->property("cx").isValid()) found << item;
		for (auto* child : item->childItems()) words(child, found);
	};
	QList<QQuickItem*> all;
	words(meters.get(), all);
	for (const auto& [vu, figure] : {std::pair{-20, "20"}, {-10, "10"}, {-7, "7"}, {-5, "5"}, {-3, "3"}, {-2, "2"}, {-1, "1"}, {0, "0"}, {1, "+1"}, {2, "+2"}, {3, "+3"}}) {
		read(vu, vu);
		int there = 0;
		for (auto* word : all) {
			if (word->property("text").toString() != QLatin1String(figure)) continue;
			const double x = word->property("cx").toDouble() - 653, y = 1022 - word->property("cy").toDouble();
			if (std::hypot(x, y) < 500) continue;                      // (20 of the hundred, on the scale below)
			EXPECT_NEAR(std::atan2(x, y) * 180 / std::numbers::pi, degrees(0), 0.01) << figure;
			++there;
		}
		EXPECT_EQ(there, 2) << figure;
	}
	const auto lamp = [&](int which) { return needles[which]->property("lamp").toDouble(); };
	const auto lights = [&](int which) { return QTest::qWaitFor([&] { return lamp(which) > 0.5; }, 200); };
	// Loud all the time, at full scale: no lamp. (The first of it is a jump.)
	read(1, -6, -0.1, -0.1);
	EXPECT_TRUE(lights(0));
	for (int i = 0; i < 400; ++i) read(1 + 0.4 * (i % 3), -6 + 0.4 * (i % 3), -0.1, -0.1);
	ASSERT_TRUE(QTest::qWaitFor([&] { return lamp(0) == 0 && lamp(1) == 0; }, 1500));
	for (int i = 0; i < 40; ++i) read(1 + 0.4 * (i % 3), -6 + 0.4 * (i % 3), -0.1, -0.1);
	EXPECT_FALSE(lights(0)) << "loud, and no jump";
	read(1, 0, -0.1, -6);
	EXPECT_FALSE(lights(1)) << "a jump that stays below full scale";
	read(1, -6, -0.1, -20);
	read(1, 0, -0.1, -0.2);
	EXPECT_TRUE(lights(1)) << "a jump to full scale";
	EXPECT_EQ(lamp(0), 0) << "each its own";
	ASSERT_TRUE(QTest::qWaitFor([&] { return lamp(1) == 0; }, 1500)) << "and out again, though it is still as loud";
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

// What is shown of a kind, wherever it is in the window: found by the name the page gives it.
std::vector<QQuickItem*> shown_named(QQuickItem* from, const QString& name) {
	std::vector<QQuickItem*> found;
	if (!from || !from->isVisible()) return found;
	if (from->objectName() == name) found.push_back(from);
	for (QQuickItem* child : from->childItems())
		for (QQuickItem* inside : shown_named(child, name)) found.push_back(inside);
	return found;
}

// The home page's headings are calm (the signal's colour is for what matters), an album's name has two lines, and what
// one goes on with has a picture of a size to see, two beside each other from the smallest window on.
TEST(Window, TheHomePageHasRoomForNamesAndForWhatOneGoesOnWith) {
	Music music("window-home-look");
	music.put("Long Band - Music for Very Long Evenings and the Unreasonably Short Mornings after Them (2022)/01 - Song.wav", 1);
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		int n = 0;
		for (const arietta::AlbumRow& a : library.albums()) library.note_left(library.album_tracks(a.id).front().id, 600 + n++, 1500, false);
	}
	Window w(music, QStringLiteral("home"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* theme = w.engine.singletonInstance<QObject*>("Arietta", "Theme");
	ASSERT_NE(theme, nullptr);
	for (const QSize& size : {QSize(1280, 800), QSize(900, 560)}) {
		SCOPED_TRACE(size.width());
		w.window->resize(size);
		w.settle(300);
		int headings = 0;
		std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
			if (!item->isVisible()) return;
			const QString text = item->property("text").toString();
			if (text == "Go on" || text == "Added lately") {
				++headings;
				EXPECT_EQ(item->property("color").value<QColor>(), theme->property("paper").value<QColor>()) << text.toStdString();
			}
			if (text.startsWith("Music for Very Long") && item->property("lineCount").isValid() && item->parentItem()->parentItem()->objectName() == "homeAlbum")
				EXPECT_EQ(item->property("lineCount").toInt(), 2);
			for (QQuickItem* child : item->childItems()) look(child);
		};
		look(w.window->contentItem());
		EXPECT_EQ(headings, 2);
		const auto tiles = shown_named(w.window->contentItem(), "homeAlbum");
		EXPECT_EQ(tiles.size(), 3u);
		const auto going = shown_named(w.window->contentItem(), "goingOn");
		ASSERT_EQ(going.size(), 1u);
		EXPECT_EQ(going.front()->property("columns").toInt(), 2);
		std::vector<QQuickItem*> entries;
		for (QQuickItem* child : going.front()->childItems())
			if (child->isVisible() && child->height() > 0) entries.push_back(child);
		ASSERT_EQ(entries.size(), 3u);
		EXPECT_GE(entries[0]->height(), 72);
		EXPECT_EQ(entries[0]->y(), entries[1]->y());
		EXPECT_GE(entries[1]->x(), entries[0]->x() + entries[0]->width());
		EXPECT_LE(entries[1]->x() + entries[1]->width(), going.front()->width() + 1);
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// An artist's picture is the cover of one of their own albums, the first by year that has one; where none has, their
// first letters. Only the tiles in view ask for theirs, whatever the library holds.
TEST(Window, AnArtistHasThePictureOfAnAlbumOfTheirs) {
	Music music("window-artists");
	qputenv("ARIETTA_CD_DRIVES", "");
	const auto picture = [&](const char* album, QColor colour) {
		QImage image(60, 60, QImage::Format_RGB32);
		image.fill(colour);
		ASSERT_TRUE(image.save(QString::fromStdString((music.dir / "music" / album / "cover.png").generic_string())));
	};
	music.put("Many Band - Plain (2001)/01 - Song.wav", 0.2);          // (no picture)
	music.put("Many Band - Blue (2005)/01 - Song.wav", 0.2);
	music.put("Many Band - Green (2009)/01 - Song.wav", 0.2);
	picture("Many Band - Blue (2005)", Qt::blue);
	picture("Many Band - Green (2009)", Qt::green);
	qint64 blue = 0;
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Blue") blue = a.id;
	}
	ASSERT_GT(blue, 0);
	Window w(music, QStringLiteral("artists"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	// A list of names, unless the listener wants tiles; that is kept.
	EXPECT_EQ(shown_named(w.window->contentItem(), "artistRows").size(), 1u);
	EXPECT_TRUE(shown_named(w.window->contentItem(), "artistTiles").empty());
	EXPECT_TRUE(shown_named(w.window->contentItem(), "artistPicture").empty());
	ASSERT_TRUE(w.tab_to(QStringLiteral("row: Key Band, 1 album  ·  2 tracks"))) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus().toStdString(), "row: Many Band, 3 albums  ·  3 tracks");
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Tiles"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_TRUE(shown_named(w.window->contentItem(), "artistRows").empty());
	EXPECT_EQ(w.playback.setting(QStringLiteral("artistsAs")).toString().toStdString(), "tiles");
	const auto pictures = [&] {
		std::map<std::string, std::string> of;
		for (QQuickItem* p : shown_named(w.window->contentItem(), "artistPicture")) of[p->property("name").toString().toStdString()] = p->property("source").toString().toStdString();
		return of;
	};
	auto of = pictures();
	ASSERT_EQ(of.size(), 3u);
	EXPECT_TRUE(of["Many Band"].starts_with("image://cover/" + std::to_string(blue) + "?")) << of["Many Band"];
	EXPECT_EQ(of["Key Band"], "");
	// The keys: one stop, the arrows from tile to tile, Enter.
	ASSERT_TRUE(w.tab_to(QStringLiteral("row: Key Band, 1 album  ·  2 tracks"))) << w.focus().toStdString();
	w.press(Qt::Key_Right);
	EXPECT_EQ(w.focus().toStdString(), "row: Many Band, 3 albums  ·  3 tracks");
	w.press(Qt::Key_Return);
	EXPECT_EQ(w.heading(), "Many Band");
	w.press(Qt::Key_Left, Qt::AltModifier);
	EXPECT_EQ(w.focus().toStdString(), "row: Many Band, 3 albums  ·  3 tracks");
	// The composers too.
	EXPECT_EQ(w.library.coverOfPerson(w.library.composers()->value(0, "personId").toLongLong(), true), "");
	// A picture that comes with the next scan is shown.
	picture("Key Band - Key Album (2020)", Qt::red);
	w.library.rescan();
	EXPECT_TRUE(QTest::qWaitFor([&] { return pictures()["Key Band"].starts_with("image://cover/"); }, 15000));
	// Ten thousand artists: the tiles in view, and few more.
	QVector<QVariantList> people;
	for (int i = 0; i < 10000; ++i) people.push_back({(qint64)(100000 + i), QStringLiteral("Band %1").arg(i), 1, 1});
	w.library.artists()->reset(people);
	w.settle(300);
	const auto tiles = shown_named(w.window->contentItem(), "artistTiles");
	ASSERT_EQ(tiles.size(), 1u);
	EXPECT_EQ(tiles.front()->property("count").toInt(), 10000);
	const size_t made = shown_named(w.window->contentItem(), "artistPicture").size();
	EXPECT_GE(made, 12u);
	EXPECT_LE(made, 80u);
	// (The window here has no provider of the library's pictures, main.cpp's: that alone may be said.)
	EXPECT_TRUE(w.complaints.filter(QRegularExpression(QStringLiteral("^(?!.*Invalid image provider: image://cover).*$"))).isEmpty()) << joined(w.complaints).toStdString();
}

// The outputs in a frame, the one in use marked; what is to be known of players on the network, and where one is
// added, beside the list where the window has room for both, else under it. Nothing runs out of the page.
TEST(Window, TheOutputsAreInAFrameWithThePlayersBesideThem) {
	Music music("window-outputs-frame");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:output"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	(void)QTest::qWaitFor([&] { return !w.playback.listingOutputs(); }, 10000);
	const auto rows = [&] {
		w.playback.outputs()->reset({{"default", "", "The system's output", "", false, false}, {"pipewire", "a", "Speakers", "PCM to 96 kHz", false, false},
		                             {"alsa", "b", "USB DAC", "PCM to 384 kHz, 32 bits, DSD64 to DSD256 as DSD", true, false}, {"network", "http://1", "Living room", "a player on the network", false, true}});
	};
	const auto marks = [&] {
		std::vector<double> at;
		std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
			if (!item->isVisible()) return;
			if (item->property("text").toString() == "In use" && item->property("caps").toBool()) at.push_back(item->mapToScene({}).y());
			for (QQuickItem* child : item->childItems()) look(child);
		};
		look(w.window->contentItem());
		return at;
	};
	for (const QSize& size : {QSize(1280, 800), QSize(900, 560), QSize(1920, 1080)}) {
		SCOPED_TRACE(size.width());
		w.window->resize(size);
		rows();
		w.settle(300);
		const auto outputs = shown_named(w.window->contentItem(), "outputFrame"), players = shown_named(w.window->contentItem(), "playersFrame");
		ASSERT_EQ(outputs.size(), 1u);
		ASSERT_EQ(players.size(), 1u);
		const QRectF list = outputs.front()->mapRectToScene(QRectF(0, 0, outputs.front()->width(), outputs.front()->height()));
		const QRectF beside = players.front()->mapRectToScene(QRectF(0, 0, players.front()->width(), players.front()->height()));
		if (size.width() > 900) {
			EXPECT_EQ(list.top(), beside.top());
			EXPECT_GT(beside.left(), list.right());
			EXPECT_GT(list.width(), 540);
		} else {
			EXPECT_GT(beside.top(), list.bottom());
			EXPECT_EQ(list.left(), beside.left());
		}
		EXPECT_LE(beside.right(), size.width() - 20);
		EXPECT_LE(list.right(), size.width() - 20);
		const auto at = marks();
		ASSERT_EQ(at.size(), 1u);
		EXPECT_GT(at.front(), list.top() + list.height() / 2 - 10) << "the third of four";
		EXPECT_LT(at.front(), list.top() + 0.76 * list.height());
	}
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

// Every text shown with the place its letters take, and every button, as far as what clips it, and what is painted
// over it, lets it be seen.
struct Shown {
	const QQuickItem* item;
	QString text;
	QRectF letters;                       // (of a button: all of it)
	double left, right, top, bottom;      // the part of the window it may be seen in
	bool button = false, scrolls = false; // scrolls: it is in something that scrolls, and may be out of view
	QRectF seen() const {
		const double x = std::max(letters.left(), left), y = std::max(letters.top(), top);
		return QRectF(x, y, std::max(0.0, std::min(letters.right(), right) - x), std::max(0.0, std::min(letters.bottom(), bottom) - y));
	}
};

// The bar a list has over its rows, at the head or the foot (KeyedList.qml): rows scroll under it.
bool bar_of_its_list(const QQuickItem* bar, const QQuickItem* row) {
	for (const QQuickItem* list = row; list; list = list->parentItem())
		if (list->inherits("QQuickListView"))
			for (const char* which : {"headerItem", "footerItem"}) {
				const auto* its = list->property(which).value<QQuickItem*>();
				if (its && (its == bar || its->isAncestorOf(bar)) && !its->isAncestorOf(row)) return true;
			}
	return false;
}

// The window's items in the order they are painted: the texts, and what hides a text painted before it.
void paint(QQuickItem* item, double left, double right, double top, double bottom, double opacity, bool scrolls, std::vector<Shown>& texts, QStringList& hidden) {
	if (!item || !item->isVisible() || (opacity *= item->opacity()) <= 0) return;
	scrolls = scrolls || item->inherits("QQuickFlickable");
	const QRectF its = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
	if (item->clip()) {
		left = std::max(left, its.left());
		right = std::min(right, its.right());
		top = std::max(top, its.top());
		bottom = std::min(bottom, its.bottom());
	}
	QList<QQuickItem*> children = item->childItems();
	std::stable_sort(children.begin(), children.end(), [](const QQuickItem* a, const QQuickItem* b) { return a->z() < b->z(); });
	const auto above = std::find_if(children.cbegin(), children.cend(), [](const QQuickItem* c) { return c->z() >= 0; });
	for (auto c = children.cbegin(); c != above; ++c) paint(*c, left, right, top, bottom, opacity, scrolls, texts, hidden);
	if (item->inherits("QQuickRectangle") && opacity >= 1 && item->property("color").value<QColor>().alpha() == 255) {
		const QRectF over(QPointF(std::max(its.left(), left), std::max(its.top(), top)), QPointF(std::min(its.right(), right), std::min(its.bottom(), bottom)));
		for (Shown& t : texts) {
			const QRectF both = over.isValid() ? t.seen() & over : QRectF();
			if (both.width() <= 3 || both.height() <= (t.button ? 1 : 4) || t.item->isAncestorOf(item)) continue;
			if (!bar_of_its_list(item, t.item)) hidden << QStringLiteral("%1 (under something: %2 by %3 of it)").arg(t.text).arg(both.width(), 0, 'f', 0).arg(both.height(), 0, 'f', 0);
			if (over.top() > t.letters.top()) t.bottom = std::min(t.bottom, over.top());
			else t.top = std::max(t.top, over.bottom());
		}
	}
	if (QByteArray(item->metaObject()->className()).startsWith("TextButton"))
		texts.push_back({item, QStringLiteral("the button ") + item->property("text").toString(), its, left, right, top, bottom, true, scrolls});
	const QString text = item->inherits("QQuickText") ? item->property("text").toString().trimmed() : QString();
	if (!text.isEmpty()) {
		const double wide = item->property("contentWidth").toDouble(), high = item->property("contentHeight").toDouble();
		const int side = item->property("effectiveHorizontalAlignment").toInt(), level = item->property("verticalAlignment").toInt();
		const double x = side == Qt::AlignRight ? item->width() - wide : side == Qt::AlignHCenter ? (item->width() - wide) / 2 : 0;
		const double y = level == Qt::AlignBottom ? item->height() - high : level == Qt::AlignVCenter ? (item->height() - high) / 2 : 0;
		texts.push_back({item, text, item->mapRectToScene(QRectF(x, y, wide, high)), left, right, top, bottom, false, scrolls});
	}
	for (auto c = above; c != children.cend(); ++c) paint(*c, left, right, top, bottom, opacity, scrolls, texts, hidden);
}

// What is wrong with the words shown: Arietta's own cut with "…" for want of room, or running out of what
// shows them (a field, a button, the window's edge); any that lie under something else, or over each other.
// Its own words are those in its own face; names of music, in the system's, are as long as they like and may
// be cut, and so may what has `long_one` in it (a folder's path).
QStringList wrong_with_words(QQuickWindow* window, const QString& long_one) {
	std::vector<Shown> all;
	QStringList found;
	paint(window->contentItem(), 0, window->width(), 0, window->height(), 1, false, all, found);
	for (const Shown& t : all) {
		const double above = t.top - t.letters.top(), under = t.letters.bottom() - t.bottom, much = t.button ? 1.5 : 4;
		if (!t.scrolls && (above > much || under > much) && !found.contains(t.text)) found << QStringLiteral("%1 (out of view: %2 above, %3 under)").arg(t.text).arg(above, 0, 'f', 0).arg(under, 0, 'f', 0);
		if (t.button) continue;
		if (t.item->property("font").value<QFont>().family() != QStringLiteral("Arietta Sans") || t.text.contains(long_one)) continue;
		double from = t.left, to = t.right;
		const QQuickItem* button = t.item->parentItem();
		if (button && QByteArray(button->metaObject()->className()).startsWith("TextButton")) {
			const QRectF its = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
			from = std::max(from, its.left());
			to = std::min(to, its.right());
		}
		if (t.item->property("truncated").toBool()) found << QStringLiteral("%1 (cut: it needs %2, has %3)").arg(t.text).arg(t.item->implicitWidth(), 0, 'f', 0).arg(t.item->width(), 0, 'f', 0);
		else if (t.letters.left() < from - 1 || t.letters.right() > to + 1)
			found << QStringLiteral("%1 (runs out: %2 to %3, has %4 to %5)").arg(t.text).arg(t.letters.left(), 0, 'f', 0).arg(t.letters.right(), 0, 'f', 0).arg(from, 0, 'f', 0).arg(to, 0, 'f', 0);
	}
	for (size_t i = 0; i < all.size(); ++i)
		for (size_t k = i + 1; k < all.size(); ++k) {
			if (all[i].button || all[k].button) continue;
			const QRectF both = all[i].seen() & all[k].seen();
			if (both.width() > 3 && both.height() > 4) found << QStringLiteral("%1 (lies over: %2)").arg(all[k].text, all[i].text);
		}
	return found;
}

// Every page in every language, in the window as it usually is and as small as it gets (a laptop of 1366 by
// 768 with the largest words has no more): no word of Arietta's own is cut or runs out of the window, and
// none, nor a button, lies under something else. Until 2026-12-25 one row that gave no way widened a whole
// page of the settings, and its paragraphs ran out with it; headings and fields were as wide as their English
// words; and with a CD in the drive and a server kept, "Settings" lay under the player's bar. In parts, each
// a test of its own, so that they can run beside each other.
struct Look {
	const char* name;
	std::vector<const char*> pages;       // what follows a space says what state the page is in
};
void PrintTo(const Look& look, std::ostream* out) { *out << look.name; }

class NoWordIsCut : public ::testing::TestWithParam<Look> {};

TEST_P(NoWordIsCut, InAnyLanguage) {
	Music music(QStringLiteral("window-cut-words-%1").arg(QString::fromLatin1(GetParam().name)).toStdString());
	{
		arietta::Library library(music.db.toStdString());
		for (const arietta::AlbumRow& a : library.albums())
			for (const arietta::TrackRow& t : library.album_tracks(a.id))
				for (int n = 0; n < 11; ++n) library.count_play(t.id);
		library.add_playlist("A list");
	}
	// A CD in the drive and a server of the listener's own: the list of pages at the left is as long as it gets.
	const cd_test::Disc disc = cd_test::write_disc(std::string("window-cut-words-cd-") + GetParam().name, {{"One", "", 500}, {"Two", "", 520}}, "Disc", "Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(disc.cue.c_str()));
	const QVariantList a_server{QVariantMap{{QStringLiteral("key"), QStringLiteral("k1")}, {QStringLiteral("address"), QStringLiteral("http://127.0.0.1:9")}, {QStringLiteral("product"), QStringLiteral("Navidrome")},
	                                        {QStringLiteral("user"), QStringLiteral("somebody")}, {QStringLiteral("salt"), QStringLiteral("s")}, {QStringLiteral("token"), QStringLiteral("t")}}};
	{
		// (Kept for the windows after it, with every explanation of the settings shown.)
		Window w(music, QStringLiteral("albums"));
		w.playback.setSetting(QStringLiteral("servers"), a_server);
		w.playback.setSetting(QStringLiteral("settingsExplanations"), true);
	}
	const QString folder = QString::fromStdString(music.dir.filename().string());
	std::map<QString, QStringList> where;
	// (A look counts once two running are the same: until then things are still finding their places.)
	const auto look = [&](Window& w, QQuickWindow* window, const char* page, std::initializer_list<QSize> sizes) {
		for (const QSize& size : sizes) {
			window->resize(size);
			for (const char* language : {"en", "de", "hr"}) {
				w.languages.choose(QString::fromLatin1(language));
				w.settle(40);
				QStringList wrong = wrong_with_words(window, folder), before;
				for (int n = 0; n < 25 && (n == 0 || wrong != before); ++n) {
					w.settle(20);
					before = std::exchange(wrong, wrong_with_words(window, folder));
				}
				for (const QString& word : wrong) where[word] << QStringLiteral("%1 %2 %3").arg(QString::fromLatin1(page)).arg(size.width()).arg(QString::fromLatin1(language));
				// (To look at them all: a folder for a picture of each. Not of the outputs, which are the computer's own.)
				const QString pictures = qEnvironmentVariable("ARIETTA_TEST_PICTURES"), name = QString::fromLatin1(page).replace(QRegularExpression(QStringLiteral("[: ]")), QStringLiteral("_"));
				if (!pictures.isEmpty() && !name.startsWith(QStringLiteral("settings_output")))
					window->grabWindow().save(QStringLiteral("%1/%2-%3-%4.png").arg(pictures, name).arg(size.width()).arg(QString::fromLatin1(language)));
			}
		}
	};
	for (const char* page : GetParam().pages) {
		const QString name = QString::fromLatin1(page);
		if (name == QStringLiteral("mini")) {
			Window w(music, QStringLiteral("albums"));
			ASSERT_NE(w.mini, nullptr);
			w.playback.playAlbum(1);
			w.desktop.setMini(true);
			w.settle(200);
			look(w, w.mini, "the mini player", {QSize(440, 150), w.mini->minimumSize()});
			w.desktop.setMini(false);
			continue;
		}
		// (The number a picture is kept under: 8 is the vectorscope, behind its warning, 32 needs a graphics card, and there is none here.)
		const int picture = name.startsWith(QStringLiteral("visuals of ")) ? name.section(QLatin1Char(' '), 2, 2).toInt() : 0;
		if (name.startsWith(QStringLiteral("visuals"))) {
			Window before(music, QStringLiteral("albums"));
			before.playback.setSetting(QStringLiteral("visual"), picture);
			before.playback.setSetting(QStringLiteral("flicker"), name.contains(QStringLiteral("asked")) ? QString() : QStringLiteral("calm"));
		}
		Window w(music, name.section(QLatin1Char(' '), 0, 0));
		ASSERT_NE(w.window, nullptr) << page << ":\n  " << joined(w.complaints).toStdString();
		if (name.endsWith(QStringLiteral("as a table"))) w.library.setAlbumsView({{QStringLiteral("list"), true}});
		if (name.endsWith(QStringLiteral("with every column")))
			w.library.setTracksView({{QStringLiteral("columns"), QStringList{QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("year"), QStringLiteral("length"), QStringLiteral("format"), QStringLiteral("rate"), QStringLiteral("bits"),
			                                                                 QStringLiteral("rating"), QStringLiteral("plays"), QStringLiteral("played"), QStringLiteral("added")}}});
		if (name.endsWith(QStringLiteral("with a profile"))) ASSERT_TRUE(w.playback.newEq(QStringLiteral("Headphones")));
		// "Play straight to it", and what is said under it.
		if (name.contains(QStringLiteral("straight way"))) {
			arietta::DeviceCaps dac;
			dac.id = "dac";
			dac.name = "HD USB Audio Interface";
			for (const uint32_t rate : {8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000}) dac.rates.push_back(rate);
			dac.max_bits = 32;
			w.playback.setDirectWay([dac](const std::string&) { return dac; }, name.endsWith(QStringLiteral("louder")) ? 0.5 : 1.0);
		}
		// (What a player elsewhere is sent at the most. Nobody is at this address.)
		if (name.endsWith(QStringLiteral("a network player"))) w.playback.chooseOutput(QStringLiteral("network"), QStringLiteral("http://127.0.0.1:9/player.xml"));
		w.playback.playAlbum(1);
		w.settle(100);
		w.playback.togglePause();
		if (name.contains(QStringLiteral("straight way"))) ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.straight().isEmpty(); }));
		if (name.endsWith(QStringLiteral("stopped"))) w.playback.stop();
		// (What the bar says of the disc lies over the foot of the page, and goes by itself.)
		if (picture) w.settle(300), w.playback.dismissMessage();
		if (name.endsWith(QStringLiteral("popped out"))) {
			w.window->setProperty("detached", true);
			w.settle(200);
			auto* floating = w.window->findChild<QQuickWindow*>(QStringLiteral("floatingVisual"));
			ASSERT_TRUE(floating && floating->isVisible());
			look(w, floating, page, {QSize(560, 315), floating->minimumSize()});
			continue;
		}
		look(w, w.window, page, {QSize(1280, 800), QSize(900, 560)});
		if (picture == 4) look(w, w.window, page, {QSize(965, 600), QSize(1000, 560)});
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	QStringList all;
	for (const auto& [word, places] : where) all << word + QStringLiteral("   [") + places.join(QStringLiteral(", ")) + QStringLiteral("]");
	EXPECT_TRUE(all.isEmpty()) << joined(all).toStdString();
}

INSTANTIATE_TEST_SUITE_P(Window, NoWordIsCut,
                         ::testing::Values(Look{"Library", {"home", "albums", "albums as a table", "album:1", "tracks", "tracks:chosen", "tracks with every column", "folders", "search:key"}},
                                           Look{"Lists", {"artists", "artist:1", "composers", "playlists", "playlist:1", "rule", "radio", "radio:find:", "queue", "listening"}},
                                           Look{"Playing", {"now", "now with a straight way", "now with a straight way, louder", "lyrics", "visuals asked", "visuals asked popped out", "visuals", "visuals of 8", "visuals of 4", "visuals of 4 popped out", "visuals of 6", "visuals of 6 popped out", "visuals of 7", "visuals of 32 stopped", "visuals popped out", "eq", "eq with a profile", "report", "disc", "disc:names", "mini"}},
                                           Look{"Settings", {"rip", "names:1", "convert:album:1", "settings:general", "settings:library", "settings:output", "settings:output for a network player", "settings:sound", "settings:about"}}),
                         [](const auto& of) { return std::string(of.param.name); });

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

// Which colour a cover has: the hue most of it is in, and how colourful it is; none for one without colour.
TEST(CoverColour, IsTheHueMostOfTheCoverIsIn) {
	const auto cover = [](const QColor& ground, const QColor& sign = QColor(), int side = 60) {
		QImage image(300, 300, QImage::Format_RGB32);
		image.fill(ground);
		if (sign.isValid())
			for (int y = 0; y < side; ++y)
				for (int x = 0; x < side; ++x) image.setPixelColor(120 + x, 120 + y, sign);
		return tone_of(image);
	};
	const auto degrees = [](const QVector3D& t) { return std::fmod(std::atan2(t.y(), t.x()) * 180 / M_PI + 360, 360.0); };
	EXPECT_EQ(tone_of(QImage()), QVector3D());
	for (const char* grey : {"#000000", "#050505", "#7F7F7F", "#FFFFFF", "#FBFBFA"}) EXPECT_LT(cover(QColor(QLatin1String(grey))).length(), 0.08) << grey;
	// (The hues of OKLab: red 29 degrees, yellow 110, green 142, blue 264.)
	EXPECT_NEAR(degrees(cover(Qt::red)), 29, 6);
	EXPECT_NEAR(degrees(cover(Qt::yellow)), 110, 6);
	EXPECT_NEAR(degrees(cover(Qt::green)), 142, 6);
	EXPECT_NEAR(degrees(cover(Qt::blue)), 264, 6);
	EXPECT_GT(cover(Qt::blue).length(), 0.8);
	EXPECT_LE(cover(Qt::blue).length(), 1.0001);
	// Arietta's own red is what means something: the ground keeps further away from it.
	EXPECT_LT(cover(QColor(QStringLiteral("#FF5A36"))).length(), cover(Qt::blue).length());
	// The average of blue and orange halves is mud; the cover is the colour there is more of.
	QImage halves(300, 300, QImage::Format_RGB32);
	halves.fill(QColor(QStringLiteral("#1A4FC0")));
	for (int y = 0; y < 300; ++y)
		for (int x = 0; x < 110; ++x) halves.setPixelColor(x, y, QColor(QStringLiteral("#E08020")));
	EXPECT_NEAR(degrees(tone_of(halves)), 262, 12);
	// A small sign on black colours the window a little, not as a red cover would.
	const QVector3D sign = cover(Qt::black, Qt::red, 40);
	EXPECT_LT(sign.length(), 0.5 * cover(Qt::red).length());
}

// Whatever the cover, on either ground: what is written can be read (WCAG 2.2: 4.5 : 1) and the red stands out
// (3 : 1), and without a cover's colour, or with more contrast, the look is the plain one.
TEST(Window, EveryCoversColourLeavesTheWordsReadable) {
	Music music("window-tones");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* theme = w.engine.singletonInstance<QObject*>("Arietta", "Theme");
	ASSERT_NE(theme, nullptr);
	const auto colour = [&](const char* name) { return theme->property(name).value<QColor>(); };
	const std::array<const char*, 4> grounds{"night", "deep", "panel", "raised"};
	theme->setProperty("glide", 0);
	const auto take = [&](const QVector3D& tone) {
		theme->setProperty("tone", tone);
		for (int i = 0; i < 100 && theme->property("tone").value<QVector3D>() != tone; ++i) QTest::qWait(5);
		ASSERT_EQ(theme->property("tone").value<QVector3D>(), tone);
	};
	for (const bool light : {false, true}) {
		theme->setProperty("light", light);
		take({});
		EXPECT_EQ(colour("night"), QColor(light ? QStringLiteral("#F5F2EB") : QStringLiteral("#131316")));
		EXPECT_EQ(colour("dim"), QColor(light ? QStringLiteral("#5B5852") : QStringLiteral("#B3AEA4")));
		EXPECT_EQ(colour("signal"), QColor(light ? QStringLiteral("#C9391A") : QStringLiteral("#FF5A36")));
		for (int hue = 0; hue < 360; hue += 10)
			for (const double length : {0.2, 0.6, 1.0}) {
				take(QVector3D(float(length * std::cos(hue * M_PI / 180)), float(length * std::sin(hue * M_PI / 180)), 0));
				const auto at = [&] { return ::testing::Message() << (light ? "light" : "dark") << ", hue " << hue << ", length " << length; };
				for (const char* ground : grounds) {
					EXPECT_GE(contrast_of(colour("paper"), colour(ground)), 7) << ground << " " << at();
					EXPECT_GE(contrast_of(colour("dim"), colour(ground)), 4.49) << ground << " " << at();
					EXPECT_GE(contrast_of(colour("signal"), colour(ground)), 3) << ground << " " << at();
				}
				// Where one is, in the rail, and the tabs of the panel beside what plays.
				EXPECT_GE(contrast_of(colour("signal"), colour("deep")), 4) << at();
				EXPECT_GE(contrast_of(colour("faint"), colour("night")), light ? 3.7 : 4.49) << at();
				// The grounds stay the night's, or paper's: never as bright, or as dark, as the cover.
				EXPECT_EQ(colour("night").lightnessF() > 0.5, light) << at();
			}
	}
	theme->setProperty("light", false);
	take({});
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The window takes the colour of the cover that plays: whole on "Now playing", a hint on the library's pages, none
// where the listener wants it plain or more contrast.
TEST(Window, TakesTheColourOfTheCoverThatPlays) {
	Music music("window-cover-colour");
	qputenv("ARIETTA_CD_DRIVES", "");
	QImage blue(200, 200, QImage::Format_RGB32);
	blue.fill(QColor(QStringLiteral("#1A4FC0")));
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* theme = w.engine.singletonInstance<QObject*>("Arietta", "Theme");
	ASSERT_NE(theme, nullptr);
	const auto tone = [&] { return theme->property("tone").value<QVector3D>().length(); };
	const auto comes_to = [&](double length) { return QTest::qWaitFor([&] { return std::abs(tone() - length) < 0.002; }, 5000); };
	EXPECT_EQ(tone(), 0);
	auto* cover = w.window->findChild<CoverColour*>(QStringLiteral("coverColour"));
	ASSERT_NE(cover, nullptr);
	const QString file = QString::fromStdString((music.dir / "blue.png").generic_string());
	ASSERT_TRUE(blue.save(file));
	cover->setFile(file);
	const double whole = tone_of(blue).length();
	EXPECT_TRUE(comes_to(0.38 * whole)) << tone();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("now"))));
	EXPECT_TRUE(comes_to(whole)) << tone();
	ASSERT_TRUE(theme->setProperty("artTint", false));
	EXPECT_TRUE(comes_to(0)) << tone();
	ASSERT_TRUE(theme->setProperty("artTint", true));
	EXPECT_TRUE(comes_to(whole)) << tone();
	ASSERT_TRUE(theme->setProperty("more", true));
	EXPECT_TRUE(comes_to(0)) << tone();
	theme->setProperty("more", false);
	EXPECT_TRUE(comes_to(whole)) << tone();
	cover->setFile({});
	EXPECT_TRUE(comes_to(0)) << tone();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The page of an album is in that album's own colour, all of it, whether it plays or not, as a CD's page is in the
// disc's; so are the pages opened from it for that album alone. Back on the albums it is a hint of what plays again.
TEST(Window, AnAlbumsPageHasItsOwnColour) {
	Music music("window-album-colour");
	qputenv("ARIETTA_CD_DRIVES", "");
	QImage green(300, 300, QImage::Format_RGB32), blue(200, 200, QImage::Format_RGB32);
	green.fill(QColor(QStringLiteral("#1E8A3C")));
	blue.fill(QColor(QStringLiteral("#1A4FC0")));
	ASSERT_TRUE(green.save(QString::fromStdString((music.dir / "music/Key Band - Key Album (2020)/cover.png").generic_string())));
	qint64 album = 0;
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		for (const arietta::AlbumRow& a : library.albums())
			if (a.title == "Key Album" && !a.cover.empty()) album = a.id;
	}
	ASSERT_GT(album, 0) << "the album has no picture";
	Window w(music, QStringLiteral("albums"), false, false, true);
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* theme = w.engine.singletonInstance<QObject*>("Arietta", "Theme");
	ASSERT_NE(theme, nullptr);
	const auto tone = [&] { return theme->property("tone").value<QVector3D>(); };
	const auto comes_to = [&](const QVector3D& to) { return QTest::qWaitFor([&] { return (tone() - to).length() < 0.02; }, 5000); };
	auto* played = w.window->findChild<CoverColour*>(QStringLiteral("coverColour"));
	ASSERT_NE(played, nullptr);
	const QString file = QString::fromStdString((music.dir / "blue.png").generic_string());
	ASSERT_TRUE(blue.save(file));
	played->setFile(file);
	const QVector3D hint = 0.38f * tone_of(blue), own = tone_of(green);
	EXPECT_TRUE(comes_to(hint)) << tone().x() << " " << tone().y();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album)));
	EXPECT_TRUE(comes_to(own)) << tone().x() << " " << tone().y();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openNames", Q_ARG(QVariant, album), Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
	w.settle(600);
	EXPECT_TRUE(comes_to(own)) << "the page of its names";
	ASSERT_TRUE(theme->setProperty("more", true));
	EXPECT_TRUE(comes_to({})) << "more contrast";
	theme->setProperty("more", false);
	EXPECT_TRUE(comes_to(own));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	EXPECT_TRUE(comes_to(hint)) << tone().x() << " " << tone().y();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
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
	QTest::qWait(900);                                               // (pressed sooner, it is the hand that pressed twice)
	w.press(Qt::Key_Space);
	w.settle(100);
	EXPECT_TRUE(w.library.folders().isEmpty());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// --- Faults an audit of 0.6.3 found in the window's pages --------------------------------------------

namespace {

QPoint middle_of(const QQuickItem* item, double across = 0.5, double down = 0.5) {
	return item->mapToScene(QPointF(item->width() * across, item->height() * down)).toPoint();
}

QQuickItem* row_of(QQuickItem* list, int index) {
	QQuickItem* row = nullptr;
	QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, index));
	return row;
}

// The first item shown (the window keeps pages that are not) of which `wanted` holds.
QQuickItem* shown_item(QQuickItem* item, const std::function<bool(QQuickItem*)>& wanted) {
	if (!item || !item->isVisible()) return nullptr;
	if (wanted(item)) return item;
	for (QQuickItem* child : item->childItems())
		if (QQuickItem* found = shown_item(child, wanted)) return found;
	return nullptr;
}
QQuickItem* shown_with(QQuickItem* item, const char* property) {
	return shown_item(item, [&](QQuickItem* i) { return i->property(property).isValid(); });
}
// A button of a page that says `text` (the player's bar has a "Play" of its own, a sign).
QQuickItem* button_saying(QQuickItem* item, const QString& text) {
	return shown_item(item, [&](QQuickItem* i) { return i->property("strong").isValid() && i->property("choice").isValid() && i->property("text").toString() == text; });
}
QQuickItem* text_saying(QQuickItem* item, const QString& text) {
	return shown_item(item, [&](QQuickItem* i) { return i->inherits("QQuickText") && i->property("text").toString() == text; });
}

// How much of an item is in view: within everything round it that clips, and the room the pages
// have above the player's bar.
QRectF in_view(const QQuickItem* item, QRectF part) {
	part = part.intersected(QRectF(0, 0, item->window()->width(), item->window()->height()));
	for (const QQuickItem* p = item->parentItem(); p; p = p->parentItem())
		if (p->clip() || p->inherits("QQuickStackView")) part = part.intersected(p->mapRectToScene(QRectF(0, 0, p->width(), p->height())));
	return part;
}
double share_in_view(const QQuickItem* item) {
	const QRectF all = item->mapRectToScene(QRectF(0, 0, item->width(), item->height())), seen = in_view(item, all);
	if (all.isEmpty()) return 0;
	return std::max(0.0, seen.width()) * std::max(0.0, seen.height()) / (all.width() * all.height());
}

void sized(Window& w, int width, int height) {
	w.window->resize(width, height);
	w.settle(250);
}

// Longer than a double click, and than the wait of a button that asks by a second press.
int past_a_double_click() { return std::max(700, QGuiApplication::styleHints()->mouseDoubleClickInterval() + 100) + 150; }

// Two clicks as a hand makes them, a tenth of a second and a little between the presses. (Qt Test's
// own double click sends both without letting a page that came with the first lay itself out.)
void click_twice(Window& w, const QPoint& at) {
	QTest::lastMouseTimestamp += 2000;
	QTest::mouseMove(w.target(), at);
	w.settle(50);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, at, 40);
	QTest::qWait(80);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, at, 40);
	QTest::lastMouseTimestamp += 2000;
}

// A key held down as a keyboard sends it: pressed, then again and again after the usual delay.
void hold_key(Window& w, int key, int ms) {
	const QString text = key == Qt::Key_Space ? QStringLiteral(" ") : QStringLiteral("\r");
	qt_handleKeyEvent(w.target(), QEvent::KeyPress, key, Qt::NoModifier, text);
	QTest::qWait(500);
	for (int t = 500; t < ms; t += 40) {
		qt_handleKeyEvent(w.target(), QEvent::KeyRelease, key, Qt::NoModifier, text, true);
		qt_handleKeyEvent(w.target(), QEvent::KeyPress, key, Qt::NoModifier, text, true);
		QTest::qWait(40);
	}
	qt_handleKeyEvent(w.target(), QEvent::KeyRelease, key, Qt::NoModifier, text);
	w.settle(150);
}

// The longest the window's thread did not come round to its events while `what` was carried out
// and for `ms` after it, in milliseconds.
double longest_hold(const std::function<void()>& what, int ms = 400) {
	QElapsedTimer clock;
	clock.start();
	qint64 last = 0, longest = 0;
	const auto look = [&] {
		const qint64 now = clock.nsecsElapsed();
		longest = std::max(longest, now - last);
		last = now;
	};
	QTimer pulse;
	pulse.setTimerType(Qt::PreciseTimer);
	QObject::connect(&pulse, &QTimer::timeout, &pulse, look);
	pulse.start(2);
	QTest::qWait(20);
	last = clock.nsecsElapsed();
	longest = 0;
	what();
	QTest::qWait(ms);
	look();                                    // (a hold that outlasted the wait)
	return (double)longest / 1e6;
}

// The line to type into, of the page shown, that holds `text`.
QQuickItem* field_with(Window& w, const QString& text) {
	return shown_item(w.window->contentItem(), [&](QQuickItem* i) { return i->inherits("QQuickTextInput") && i->property("text").toString() == text; });
}

qint64 album_called(LibraryStore& library, const QString& title) {
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == title) return library.albums()->value(i, "albumId").toLongLong();
	return 0;
}

}  // namespace

// Rows chosen in a list of a whole library do not hold the window: the choice was kept in QML's
// Set, which takes a second for 30,000 keys and eleven for 100,000, and one was made of every row
// whenever the list changed while a single row was chosen (each step of a scan).
// ARIETTA_TEST_ROWS: how many rows (30,000 otherwise).
TEST(Window, AListOfManyRowsWithOneChosenDoesNotHoldTheWindow) {
	Music music("window-many-rows");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(300);
	QQuickItem* list = shown_with(w.window->contentItem(), "keyRole");
	ASSERT_NE(list, nullptr);
	RowModel* tracks = w.library.tracks();
	const QVariantList like = tracks->snapshot().value(0);
	ASSERT_FALSE(like.isEmpty());
	const auto rows = [&](int n) {
		QVector<QVariantList> all;
		for (int i = 0; i < n; ++i) {
			all.push_back(like);
			all.back()[0] = (qint64)(i + 1000);
		}
		return all;
	};
	const auto chosen = [&] { return list->property("chosenCount").toInt(); };
	const int many = qEnvironmentVariableIsSet("ARIETTA_TEST_ROWS") ? qEnvironmentVariableIntValue("ARIETTA_TEST_ROWS") : 30000;
	const double most = 400.0 * many / 30000;               // (1 s and more before; some 50 ms on a computer at rest)
	tracks->reset(rows(many));
	w.settle(300);

	// None chosen: what a row that comes costs by itself.
	ASSERT_EQ(chosen(), 0);
	QVector<QVariantList> next = rows(many + 1);
	const double none = longest_hold([&] { tracks->update(std::move(next)); });

	// One chosen by a click.
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, row_of(list, 2)->mapToScene(QPointF(40, 10)).toPoint());
	w.settle(100);
	ASSERT_EQ(chosen(), 1);
	next = rows(many + 2);
	EXPECT_LT(longest_hold([&] { tracks->update(std::move(next)); }), none + most) << "a row that comes";
	EXPECT_EQ(chosen(), 1);

	// Another order of the same rows, and a row while another page is shown (this one is kept).
	next = rows(many + 2);
	std::reverse(next.begin(), next.end());
	EXPECT_LT(longest_hold([&] { tracks->update(std::move(next)); }), none + most) << "another order";
	EXPECT_EQ(chosen(), 1);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	w.settle(300);
	next = rows(many + 3);
	std::reverse(next.begin(), next.end());
	EXPECT_LT(longest_hold([&] { tracks->update(std::move(next)); }), none + most) << "while the albums are shown";
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("tracks"))));
	w.settle(300);

	// All of them; one taken away by Ctrl+click.
	list->forceActiveFocus();
	EXPECT_LT(longest_hold([&] { QTest::keyClick(w.target(), Qt::Key_A, Qt::ControlModifier); }), 2 * most) << "Ctrl+A";
	EXPECT_EQ(chosen(), many + 3);
	EXPECT_LT(longest_hold([&] { QTest::mouseClick(w.target(), Qt::LeftButton, Qt::ControlModifier, row_of(list, 3)->mapToScene(QPointF(40, 10)).toPoint()); }), 2 * most) << "Ctrl+click";
	EXPECT_EQ(chosen(), many + 2);
	EXPECT_FALSE(row_of(list, 3)->property("picked").toBool());
	EXPECT_TRUE(row_of(list, 4)->property("picked").toBool());

	// What is chosen is what was chosen: gone with its row, and with no other.
	EXPECT_LT(longest_hold([&] { tracks->update(rows(1000)); }), none + 2 * most) << "rows that go";
	EXPECT_EQ(chosen(), 1000);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The artists' names are looked up by name (a click on one opens its page): put into QML's Map at
// every change of the library, 20,000 of them held the window for two seconds. A name that is a
// word of the language of the pages itself is a name like any other.
TEST(Window, ManyArtistsDoNotHoldTheWindow) {
	Music music("window-many-artists");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto id_of = [&](const char* name) {
		QVariant id;
		QMetaObject::invokeMethod(w.window, "artistId", Q_RETURN_ARG(QVariant, id), Q_ARG(QVariant, QString::fromLatin1(name)));
		return id.toLongLong();
	};
	EXPECT_GT(id_of(" key band "), 0);
	EXPECT_EQ(id_of("constructor"), 0);
	EXPECT_EQ(id_of("__proto__"), 0);
	QVector<QVariantList> people{{(qint64)7, "Constructor", 1, 1}, {(qint64)8, "__proto__", 1, 1}, {(qint64)9, "1984", 1, 1}, {(qint64)10, "Twice", 1, 1}, {(qint64)11, "twice", 1, 1}};
	for (int i = 0; i < 20000; ++i) people.push_back({(qint64)(100 + i), QStringLiteral("Band %1").arg(i), 1, 1});
	w.library.artists()->reset(people);
	QElapsedTimer clock;
	clock.start();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "indexArtists"));
	EXPECT_LT(clock.elapsed(), 600);
	EXPECT_EQ(id_of("constructor"), 7);
	EXPECT_EQ(id_of("__proto__"), 8);
	EXPECT_EQ(id_of("1984"), 9);
	EXPECT_EQ(id_of("Twice"), 0) << "two of one name: neither can be meant";
	EXPECT_EQ(id_of("band 19999"), 20099);
	EXPECT_EQ(id_of("tostring"), 0);
}

// Names typed on "Edit tags" are asked about before the page is left, as a rule, an equaliser's
// changes and a CD's names are, whichever way it is left. They were gone without a word.
TEST(Window, NamesTypedAreAskedAboutBeforeTheirPageIsLeft) {
	Music music("window-names-unkept");
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const std::string way : {"Escape", "Alt+Left", "a page in the rail", "closing the window"}) {
		for (const bool typed : {false, true}) {
			SCOPED_TRACE(way + (typed ? ", typed" : ", nothing typed"));
			Window w(music, QStringLiteral("albums"));
			ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
			int quits = 0;
			QObject::connect(&w.engine, &QQmlEngine::quit, &w.engine, [&] { ++quits; });
			QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
			ASSERT_NE(question, nullptr);
			const qint64 album = album_called(w.library, QStringLiteral("Key Album"));
			ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album)));
			w.settle(200);
			QMetaObject::invokeMethod(w.window, "openNames", Q_ARG(QVariant, album), Q_ARG(QVariant, false), Q_ARG(QVariant, false));
			w.settle(200);
			ASSERT_EQ(w.heading(), QStringLiteral("Edit tags"));
			ASSERT_TRUE(w.tab_to([&](const QString& f) {
				return f.startsWith(QStringLiteral("field")) && w.window->activeFocusItem()->property("text").toString() == QStringLiteral("Key Album");
			})) << w.focus().toStdString();
			if (typed) {
				w.press(Qt::Key_End);
				for (const char c : std::string(" typed")) QTest::keyClick(w.target(), c);
				w.settle(60);
			}
			w.press(Qt::Key_Escape);                        // off the field
			if (way == "Escape") w.press(Qt::Key_Escape);   // back
			else if (way == "Alt+Left") w.press(Qt::Key_Left, Qt::AltModifier);
			else if (way == "a page in the rail") QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("queue")));
			else w.window->close();
			w.settle(300);
			const bool asked = question->property("opened").toBool();
			EXPECT_EQ(asked, typed);
			if (!typed) {
				EXPECT_TRUE(w.heading() != QStringLiteral("Edit tags") || quits == 1) << "a page with nothing typed is left at once";
				continue;
			}
			EXPECT_EQ(w.heading().toStdString(), "Edit tags");
			EXPECT_EQ(quits, 0) << "Arietta ends with what was typed";
			if (!asked) continue;
			// "As it was" leaves it, and nothing is kept.
			ASSERT_TRUE(QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, false)));
			w.settle(200);
			EXPECT_TRUE(w.heading() != QStringLiteral("Edit tags") || quits == 1);
			EXPECT_FALSE(w.library.scanning());
			EXPECT_GT(album_called(w.library, QStringLiteral("Key Album")), 0);
			EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
		}
	}
}

// An album's names changed make it another album of the library, with another number. Its page
// follows it there, however the names were kept: from the question asked when "Edit tags" is left
// (that page is gone when the files have been read again), with another page opened meanwhile,
// which was closed when they had been, or while the files were being read already (the names are
// taken in by the reading after that one), or both. "Edit tags" underneath goes with the album
// too: what is typed there afterwards is kept (it went to the number of before, and was lost).
TEST(Window, AnAlbumsPageFollowsItsNewNames) {
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const std::string how : {"kept on leaving", "another page opened meanwhile", "during a scan", "another page opened during a scan"}) {
		SCOPED_TRACE(how);
		const bool elsewhere = how.starts_with("another page opened");
		Music music("window-names-follow");
		Window w(music, QStringLiteral("albums"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		const qint64 album = album_called(w.library, QStringLiteral("Key Album")), other = album_called(w.library, QStringLiteral("Other Album"));
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album)));
		w.settle(200);
		QMetaObject::invokeMethod(w.window, "openNames", Q_ARG(QVariant, album), Q_ARG(QVariant, false), Q_ARG(QVariant, false));
		w.settle(200);
		ASSERT_TRUE(w.tab_to([&](const QString& f) {
			return f.startsWith(QStringLiteral("field")) && w.window->activeFocusItem()->property("text").toString() == QStringLiteral("Key Album");
		})) << w.focus().toStdString();
		w.press(Qt::Key_End);
		for (const char c : std::string(" Anew")) QTest::keyClick(w.target(), c);
		w.settle(60);
		w.press(Qt::Key_Escape);
		QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
		if (how == "during a scan") {
			w.library.rescan();
			ASSERT_TRUE(w.library.scanning());
			QQuickItem* names = shown_with(w.window->contentItem(), "unkeptWhat");
			ASSERT_NE(names, nullptr);
			ASSERT_TRUE(QMetaObject::invokeMethod(names, "keep"));
		} else {
			if (elsewhere) ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, other)));
			else w.press(Qt::Key_Escape);
			ASSERT_TRUE(QTest::qWaitFor([&] { return question->property("opened").toBool(); }, 2000));
			if (how == "another page opened during a scan") {
				// The scan is through with the files by the time the names are kept, and the window has not
				// heard of its end yet: that end is not the one the page waits for.
				w.library.rescan();
				std::this_thread::sleep_for(std::chrono::milliseconds(2000));
				ASSERT_TRUE(w.library.scanning());
			}
			ASSERT_TRUE(QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, true)));
		}
		ASSERT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning() && album_called(w.library, QStringLiteral("Key Album Anew")) > 0; }, 20000));
		w.settle(300);
		if (elsewhere) {
			EXPECT_EQ(w.heading(), QStringLiteral("Other Album")) << "the page looked at was closed";
			ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "goBack", Q_ARG(QVariant, false)));
			w.settle(200);
			// "Edit tags" shows what was kept, with nothing left to keep.
			EXPECT_EQ(w.heading(), QStringLiteral("Edit tags"));
			EXPECT_TRUE(field_with(w, QStringLiteral("Key Album Anew")));
			// The year put right as well now.
			QQuickItem* names = shown_with(w.window->contentItem(), "unkeptWhat");
			QQuickItem* year = field_with(w, QStringLiteral("2020"));
			ASSERT_NE(names, nullptr);
			ASSERT_NE(year, nullptr);
			EXPECT_FALSE(names->property("unkept").toBool()) << "nothing is left to keep";
			year->setProperty("text", QStringLiteral("1987"));
			ASSERT_TRUE(names->property("unkept").toBool());
			ASSERT_TRUE(QMetaObject::invokeMethod(names, "keep"));
			ASSERT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning() && w.heading() != QStringLiteral("Edit tags"); }, 20000));
			w.settle(200);
			EXPECT_FALSE(question->property("opened").toBool());
			EXPECT_EQ(w.library.albumNames(album_called(w.library, QStringLiteral("Key Album Anew"))).value("date").toString(), QStringLiteral("1987"));
		}
		EXPECT_EQ(w.heading(), QStringLiteral("Key Album Anew"));
		EXPECT_EQ(w.library.albumTracks()->count(), 2);
		const QQuickItem* page = shown_with(w.window->contentItem(), "albumKey");
		ASSERT_NE(page, nullptr);
		EXPECT_EQ(page->property("albumKey").toLongLong(), album_called(w.library, QStringLiteral("Key Album Anew")));
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
}

// The files read again with "Edit tags" open (another program's names, or names kept from another
// page) make the album another one, with another number. The page goes with it: with nothing typed it
// shows the names of now, and what was typed stays and is kept for the album as it is by then.
TEST(Window, EditTagsGoesWithItsAlbum) {
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const bool typed : {false, true}) {
		SCOPED_TRACE(typed ? "typed" : "nothing typed");
		Music music("window-names-with-album");
		Window w(music, QStringLiteral("albums"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		const qint64 album = album_called(w.library, QStringLiteral("Key Album"));
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album)));
		QMetaObject::invokeMethod(w.window, "openNames", Q_ARG(QVariant, album), Q_ARG(QVariant, false), Q_ARG(QVariant, false));
		w.settle(200);
		QQuickItem* names = shown_with(w.window->contentItem(), "unkeptWhat");
		ASSERT_NE(names, nullptr);
		QQuickItem* year = field_with(w, QStringLiteral("2020"));
		ASSERT_NE(year, nullptr);
		if (typed) year->setProperty("text", QStringLiteral("1987"));
		w.library.correctAlbum(album, {{"album", "Key Album Elsewhere"}}, {});
		ASSERT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning() && album_called(w.library, QStringLiteral("Key Album Elsewhere")) > 0; }, 20000));
		w.settle(200);
		const qint64 now = album_called(w.library, QStringLiteral("Key Album Elsewhere"));
		ASSERT_NE(now, album);                                           // (else there is nothing to look at here)
		EXPECT_EQ(w.heading(), QStringLiteral("Edit tags"));
		EXPECT_EQ(names->property("albumId").toLongLong(), now);
		EXPECT_EQ(names->property("unkept").toBool(), typed);
		EXPECT_EQ(field_with(w, QStringLiteral("Key Album Elsewhere")) != nullptr, !typed);
		EXPECT_EQ(year->property("text").toString(), typed ? QStringLiteral("1987") : QStringLiteral("2020"));
		if (!typed) continue;
		ASSERT_TRUE(QMetaObject::invokeMethod(names, "keep"));
		// Until the files have been read again nothing more can be typed: it would go with the page.
		EXPECT_FALSE(year->isEnabled());
		ASSERT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning() && w.heading() != QStringLiteral("Edit tags"); }, 20000));
		w.settle(200);
		EXPECT_EQ(w.library.albumNames(now).value("date").toString(), QStringLiteral("1987"));
		EXPECT_EQ(w.heading(), QStringLiteral("Key Album Elsewhere"));
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
}

// With nothing typed nothing is asked, also where the files (or a CD's own text) have spaces around
// a name that the window takes away and the library keeps: a no-break space, an ideographic one, a
// blank in front. Those can be taken out, which is a change; a blank typed behind a name is none.
TEST(Window, SpacesAroundANameAreNoChange) {
	qputenv("ARIETTA_CD_DRIVES", "");
	Music music("window-names-spaces");
	const auto album_of = [](const std::string& name, const std::string& say) {
		const std::string folder = "window-names-spaces/music/" + say;
		fs::create_directories(test_files::temp_dir() / folder);
		test_files::write_file(folder + "/01.flac", test_files::flac_tagged({{"ALBUM", name}, {"ALBUMARTIST", name}, {"ARTIST", name}, {"TITLE", name}, {"GENRE", name}, {"DATE", "1994"}}));
	};
	const std::string hard = "\xC2\xA0Hard\xC2\xA0", wide = "\xE3\x80\x80Wide\xE3\x80\x80";
	album_of(hard, "a");
	album_of(wide, "b");
	album_of("  Plain ", "c");
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* question = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
	ASSERT_NE(question, nullptr);
	for (const std::string& name : {hard, wide, std::string("Plain")}) {
		SCOPED_TRACE(name);
		const QString title = QString::fromStdString(name);
		const qint64 album = album_called(w.library, title);
		ASSERT_GT(album, 0) << "the library has not kept the name as the file says it";
		QMetaObject::invokeMethod(w.window, "openNames", Q_ARG(QVariant, album), Q_ARG(QVariant, false), Q_ARG(QVariant, false));
		w.settle(100);
		const QQuickItem* page = shown_with(w.window->contentItem(), "unkeptWhat");
		QQuickItem* field = field_with(w, title);
		ASSERT_NE(page, nullptr);
		ASSERT_NE(field, nullptr);
		EXPECT_FALSE(page->property("unkept").toBool()) << "nothing was typed";
		field->setProperty("text", title.trimmed() + QStringLiteral(" X"));
		EXPECT_TRUE(page->property("unkept").toBool());
		field->setProperty("text", title.trimmed());
		EXPECT_EQ(page->property("unkept").toBool(), title != title.trimmed()) << "the space can be taken out";
		field->setProperty("text", title);
		if (title == title.trimmed()) field->setProperty("text", title + QStringLiteral("  "));
		EXPECT_FALSE(page->property("unkept").toBool());
		QMetaObject::invokeMethod(w.window, "goBack", Q_ARG(QVariant, false));
		w.settle(200);
		EXPECT_FALSE(question->property("opened").toBool()) << "asked about names nobody changed";
		if (question->property("opened").toBool()) QMetaObject::invokeMethod(question, "answer", Q_ARG(QVariant, false));
		w.settle(200);
	}
	// A CD's own text (Latin-1 on the disc).
	const cd_test::Disc image = cd_test::write_disc("window-names-spaces-disc", {{" One", "\xA0" "Guest\xA0", 330}, {"Two", "", 330}}, " First Disc", "\xA0" "Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	w.discs.lookNow();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("disc"))));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openDiscNames"));
	w.settle(200);
	const QQuickItem* page = shown_with(w.window->contentItem(), "unkeptWhat");
	QQuickItem* field = field_with(w, QStringLiteral(" First Disc"));
	ASSERT_NE(page, nullptr);
	ASSERT_NE(field, nullptr) << w.discs.title().toStdString();
	EXPECT_FALSE(page->property("unkept").toBool()) << "nothing was typed";
	field->setProperty("text", QStringLiteral("First Disc"));
	EXPECT_TRUE(page->property("unkept").toBool()) << "the blank can be taken out";
	field->setProperty("text", QStringLiteral(" First Disc"));
	EXPECT_FALSE(page->property("unkept").toBool());
	qputenv("ARIETTA_CD_DRIVES", "");
	w.discs.lookNow();
	fs::remove(image.cue);
	fs::remove(fs::path(image.cue).replace_extension(".bin"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A double click on an album plays it, as both views say of themselves, from its first track; and
// it never presses what the album's page has under the pointer by then: on an album without a
// picture that was "Find cover online", which sent the album's title and artist to MusicBrainz.
// The second press of any click that brought a page does nothing there.
TEST(Window, ADoubleClickOnAnAlbumPlaysItAndAsksNobody) {
	Music music("window-double-click");
	qputenv("ARIETTA_CD_DRIVES", "");
	const QStringList bands = {QStringLiteral("Aaa"), QStringLiteral("Bbb"), QStringLiteral("Ccc"), QStringLiteral("Ddd")};
	for (int b = 0; b < bands.size(); ++b)
		for (int i = 1; i <= 24; ++i)
			music.put(QStringLiteral("%1 Band - %1 Album (202%2)/%3 - %1 Song %3.wav").arg(bands[b]).arg(b).arg(i, 2, 10, QLatin1Char('0')).toStdString(), 1.0);
	music.put("0 Deep/0 Deeper/0 Deepest/Zzz Band - Zzz Album (1999)/01 - Zzz Song.wav", 1.0);
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	// The first tile lies where the album's page has its picture, the third over its tracks.
	for (const std::string where : {"tiles", "lines", "home"}) {
		for (const int index : {0, 2}) {
			SCOPED_TRACE(where + " " + std::to_string(index));
			FakeCatalogue catalogue;                // MusicBrainz' place: notes what it is asked, knows nothing
			Window w(music, where == "home" ? QStringLiteral("home") : QStringLiteral("albums"));
			ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
			w.lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
			w.lookup.setPause(10);
			if (where == "lines") {
				QVariantMap view = w.library.albumsView();
				view[QStringLiteral("list")] = true;
				w.library.setAlbumsView(view);
			}
			w.settle(300);
			QPoint at;
			if (where == "home") {
				// (A tile of "Added lately": a press of it opens the album.)
				QQuickItem* title = text_saying(w.window->contentItem(), index == 0 ? QStringLiteral("Aaa Album") : QStringLiteral("Ccc Album"));
				ASSERT_NE(title, nullptr);
				at = title->mapToScene(QPointF(20, -40)).toPoint();
			} else {
				QQuickItem* list = shown_with(w.window->contentItem(), where == "lines" ? "keyRole" : "cellHeight");
				ASSERT_NE(list, nullptr);
				QQuickItem* album = row_of(list, index);
				ASSERT_NE(album, nullptr);
				ASSERT_TRUE(album->property("title").toString().startsWith(bands[index]));
				at = middle_of(album, where == "lines" ? 0.3 : 0.5, 0.4);
			}
			click_twice(w, at);
			(void)QTest::qWaitFor([&] { return w.playback.playing() || !catalogue.asked.isEmpty(); }, 1500);
			w.settle(200);
			EXPECT_TRUE(catalogue.asked.isEmpty()) << "what the album is called was sent out unasked";
			EXPECT_EQ(w.heading(), bands[index] + QStringLiteral(" Album"));
			EXPECT_EQ(w.playback.title(), bands[index] + QStringLiteral(" Song 01")) << "a double click plays the album";
			EXPECT_EQ(w.playback.queue()->count(), 24);
			w.playback.stop();
			EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
		}
	}
	// The words typed above narrow the folder, and are gone in the next one.
	{
		Window w(music, QStringLiteral("folders"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.settle(200);
		ASSERT_NE(text_saying(w.window->contentItem(), QStringLiteral("0 Deep")), nullptr);
		ASSERT_TRUE(w.tab_to([](const QString& f) { return f.contains(QStringLiteral("Filter this folder")); })) << w.focus().toStdString();
		for (const char c : std::string("nosuch")) QTest::keyClick(w.target(), c);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folderFolders()->count() == 0; }));
		w.settle(100);
		EXPECT_NE(text_saying(w.window->contentItem(), QStringLiteral("Nothing here has these words")), nullptr);
		w.press(Qt::Key_Escape);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folderFolders()->count() > 0; }));
		for (const char c : std::string("deep")) QTest::keyClick(w.target(), c);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folderFolders()->count() == 1; }));
		w.library.openFolder(w.library.folderFolders()->value(0, "key").toString());
		w.settle(400);
		EXPECT_EQ(w.library.folder().value(QStringLiteral("words")).toString(), QString());
		EXPECT_EQ(text_saying(w.window->contentItem(), QStringLiteral("deep")), nullptr);
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
	// A double click on a folder opens that folder, not what lies in the same place inside it.
	{
		Window w(music, QStringLiteral("folders"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.settle(200);
		QQuickItem* folder = text_saying(w.window->contentItem(), QStringLiteral("0 Deep"));
		ASSERT_NE(folder, nullptr);
		click_twice(w, middle_of(folder));
		w.settle(300);
		EXPECT_TRUE(w.library.folder().value(QStringLiteral("path")).toString().endsWith(QStringLiteral("/0 Deep"))) << w.library.folder().value(QStringLiteral("path")).toString().toStdString();
		folder = text_saying(w.window->contentItem(), QStringLiteral("0 Deeper"));
		ASSERT_NE(folder, nullptr);
		QTest::qWait(past_a_double_click());
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(folder));
		w.settle(200);
		EXPECT_TRUE(w.library.folder().value(QStringLiteral("path")).toString().endsWith(QStringLiteral("/0 Deeper")));
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
	// A click elsewhere on the page that came is that page's at once.
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QQuickItem* list = shown_with(w.window->contentItem(), "cellHeight");
	ASSERT_NE(list, nullptr);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(row_of(list, 3), 0.5, 0.4));
	QTest::qWait(60);
	QQuickItem* play = button_saying(w.window->contentItem(), QStringLiteral("Play"));
	ASSERT_NE(play, nullptr);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(play));
	EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.title() == QStringLiteral("Ddd Song 01"); }, 3000));
	w.playback.stop();
}

// What is done on an album's page is done with the form chosen there: of a disc with a stereo and
// a multichannel area "Next", "Queue", a playlist and the rows' own menus took the stereo one
// whatever was chosen, while "Play" played the other.
TEST(Window, TheFormChosenOnAnAlbumsPageIsWhatIsQueued) {
	Music music("window-two-forms");
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		sacd_test::ImageSpec stereo, surround;
		stereo.album_title = "Aaa Disc";
		stereo.album_artist = "Aaa Artist";
		stereo.tracks = {{2, 100, "One in stereo"}, {102, 100, "Two in stereo"}};
		stereo.frames.assign(204, std::vector<uint8_t>(4704 * 2, 0x69));
		surround.channels = 6;
		surround.tracks = {{2, 100, "One in six"}, {102, 100, "Two in six"}};
		surround.frames.assign(204, std::vector<uint8_t>(4704 * 6, 0x69));
		fs::create_directories(music.dir / "music" / "Discs");
		fs::rename(sacd_test::write_image("window-two-forms.iso", stereo, &surround).path, music.dir / "music" / "Discs" / "Aaa Disc.iso");
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const qint64 disc = album_called(w.library, QStringLiteral("Aaa Disc"));
	ASSERT_GT(disc, 0);
	const qint64 mine = w.library.newPlaylist(QStringLiteral("Mine"));
	ASSERT_GT(mine, 0);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, disc)));
	w.settle(200);
	ASSERT_EQ(w.heading(), QStringLiteral("Aaa Disc"));
	const auto queued = [&] {
		QStringList titles;
		for (const QVariant& t : w.playback.queue()->values(QStringLiteral("title"))) titles << t.toString();
		return titles.join(QStringLiteral(", "));
	};
	const auto emptied = [&] {
		w.playback.stop();
		w.playback.clearQueue();
		w.settle(100);
	};
	const auto from_the_menu = [&](const QString& deed) {
		w.press(Qt::Key_Menu);
		for (int i = 0; i < 12 && w.focus() != QStringLiteral("menu item: ") + deed; ++i) w.press(Qt::Key_Down);
		ASSERT_EQ(w.focus(), QStringLiteral("menu item: ") + deed);
		w.press(Qt::Key_Return);
	};
	QObject* chooser = w.window->findChild<QObject*>(QStringLiteral("playlistChooser"));
	ASSERT_NE(chooser, nullptr);
	const auto in_the_playlist = [&] {
		(void)QTest::qWaitFor([&] { return chooser->property("opened").toBool(); }, 2000);
		QMetaObject::invokeMethod(chooser, "putAll", Q_ARG(QVariant, mine), Q_ARG(QVariant, false));
		w.library.openPlaylist(mine);
		QStringList titles;
		for (const QVariant& t : w.library.playlistEntries()->values(QStringLiteral("title"))) titles << t.toString();
		while (w.library.playlistEntries()->count() > 0) w.library.removeFromPlaylist(mine, 0);
		w.settle(200);
		return titles.join(QStringLiteral(", "));
	};
	for (const bool other : {false, true}) {
		SCOPED_TRACE(other ? "6 channels" : "stereo");
		const QString one = other ? QStringLiteral("One in six") : QStringLiteral("One in stereo");
		const QString both = one + (other ? QStringLiteral(", Two in six") : QStringLiteral(", Two in stereo"));
		if (other) {
			// The button that says "Stereo" says "6 channels" when pressed.
			QQuickItem* form = button_saying(w.window->contentItem(), QStringLiteral("Stereo"));
			ASSERT_NE(form, nullptr);
			QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(form));
			w.settle(100);
			ASSERT_EQ(form->property("text").toString(), QStringLiteral("6 channels"));
		}
		for (const char* button : {"Play", "Next", "Queue"}) {
			emptied();
			QQuickItem* pressed = button_saying(w.window->contentItem(), QLatin1String(button));
			ASSERT_NE(pressed, nullptr) << button;
			QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(pressed));
			EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() == 2; }, 3000));
			EXPECT_EQ(queued(), both) << button;
		}
		QQuickItem* page = shown_with(w.window->contentItem(), "otherForm");
		ASSERT_NE(page, nullptr);
		QQuickItem* more = button_saying(w.window->contentItem(), QStringLiteral("More…"));
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(more));
		w.settle(200);
		for (int i = 0; i < 12 && w.focus() != QStringLiteral("menu item: Add to a playlist…"); ++i) w.press(Qt::Key_Down);
		w.press(Qt::Key_Return);
		EXPECT_EQ(in_the_playlist(), both) << "the album into a playlist";
		// A row's own menu, and what is done with several chosen.
		QQuickItem* list = shown_with(w.window->contentItem(), "withAlbum");
		ASSERT_NE(list, nullptr);
		const auto keys_on_the_first = [&] {
			list->forceActiveFocus(Qt::TabFocusReason);
			w.press(Qt::Key_Home);
		};
		for (const char* deed : {"Play from here", "Play next", "Add to the queue"}) {
			emptied();
			keys_on_the_first();
			from_the_menu(QLatin1String(deed));
			EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() > 0; }, 3000));
			EXPECT_EQ(queued(), QLatin1String(deed) == QLatin1String("Play from here") ? both : one) << deed;
		}
		keys_on_the_first();
		from_the_menu(QStringLiteral("Add to a playlist…"));
		EXPECT_EQ(in_the_playlist(), one) << "a row into a playlist";
		for (const char* deed : {"Play", "Play next", "Add to the queue"}) {
			emptied();
			keys_on_the_first();
			w.press(Qt::Key_A, Qt::ControlModifier);
			from_the_menu(QLatin1String(deed));
			EXPECT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() == 2; }, 3000));
			EXPECT_EQ(queued(), both) << "all chosen, " << deed;
		}
		// A rating is given to the row that shows it, whatever plays.
		w.press(Qt::Key_4);
		w.settle(100);
		EXPECT_EQ(w.library.albumTracks()->value(0, "rating").toInt(), 8);
		w.press(Qt::Key_0);
		w.press(Qt::Key_Escape);
	}
	w.playback.stop();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A rating or a note given on "Tracks by ...", "Genre: ..." and "Year: ..." is shown there, a click
// on the mark a track has takes the rating away there as it does elsewhere, and what a scan finds
// comes into the list, which stays there however long it is looked at.
TEST(Window, ARatingGivenOnARelatedPageIsShownThere) {
	Music music("window-related-rating");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album_called(w.library, QStringLiteral("Key Album")))));
	w.settle(200);
	arietta::Library beside(music.db.toStdString());
	// The same on the album's own page first (where it was right), then on the page of the year.
	for (const char* page : {"Key Album", "Year: 2020"}) {
		SCOPED_TRACE(page);
		if (w.heading() != QLatin1String(page)) {
			ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "related", Q_ARG(QVariant, QStringLiteral("year")), Q_ARG(QVariant, 2020)));
			w.settle(300);
		}
		ASSERT_EQ(w.heading(), QLatin1String(page));
		QQuickItem* list = shown_with(w.window->contentItem(), "withAlbum");
		ASSERT_NE(list, nullptr);
		ASSERT_EQ(list->property("count").toInt(), 2);
		const auto row = [&] { return row_of(list, 1); };
		const auto shown = [&] {
			const QQuickItem* rating = item_with(row(), "pointed");
			return rating ? rating->property("value").toInt() : -1;
		};
		const auto fourth_mark = [&] {
			QList<QQuickItem*> marks;
			std::function<void(QQuickItem*)> marks_in = [&](QQuickItem* item) {
				if (item->property("pointedAt").isValid()) marks << item;
				for (QQuickItem* child : item->childItems()) marks_in(child);
			};
			marks_in(row());
			return marks.value(3);
		};
		ASSERT_NE(row(), nullptr);
		const qint64 track = row()->property("trackId").toLongLong();
		ASSERT_GT(track, 0);
		QTest::mouseMove(w.target(), middle_of(row(), 0.3));
		w.settle(100);
		ASSERT_NE(fourth_mark(), nullptr);
		const auto kept = [&] {
			arietta::TrackRow t;
			return beside.track(track, t) ? t.rating : -1;
		};
		const auto click_the_fourth = [&] {
			QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(fourth_mark()));
			w.settle(200);
			QTest::mouseMove(w.target(), middle_of(row(), 0.3));      // off the marks, which show the pointer's place
			w.settle(100);
		};
		ASSERT_EQ(kept(), 0);
		click_the_fourth();
		EXPECT_EQ(kept(), 8);
		EXPECT_EQ(shown(), 8);
		click_the_fourth();
		EXPECT_EQ(kept(), 0) << "the mark a track has takes its rating away";
		EXPECT_EQ(shown(), 0);

		// By the keys (the row is the list's current one), for all rows chosen, and a note.
		w.library.rate(track, 0);
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(row(), 0.3));
		list->forceActiveFocus(Qt::TabFocusReason);
		w.press(Qt::Key_3);
		w.settle(200);
		EXPECT_EQ(kept(), 6);
		EXPECT_EQ(shown(), 6);
		w.press(Qt::Key_A, Qt::ControlModifier);
		w.press(Qt::Key_2);
		w.settle(200);
		EXPECT_EQ(kept(), 4);
		EXPECT_EQ(shown(), 4);
		w.press(Qt::Key_0);
		w.library.rate(track, 0);
		w.library.setTrackNote(track, QStringLiteral("a word on ") + QLatin1String(page));
		w.settle(100);
		RowModel* model = list->property("model").value<RowModel*>();
		ASSERT_NE(model, nullptr);
		EXPECT_EQ(model->value(1, QStringLiteral("note")).toString().toStdString(), std::string("a word on ") + page);
	}
	// A track that comes into the library is in the list too, and the list stays where it is: it is
	// the same list. The engine's tidying up of what nobody holds leaves it alone.
	QQuickItem* list = shown_with(w.window->contentItem(), "withAlbum");
	QPointer<RowModel> model = list->property("model").value<RowModel*>();
	w.engine.collectGarbage();
	w.settle(100);
	ASSERT_FALSE(model.isNull()) << "the list's tracks are gone";
	music.put("Key Band - Key Album (2020)/03 - Third.wav", 1.0);
	w.library.rescan();
	EXPECT_TRUE(QTest::qWaitFor([&] { return !w.library.scanning() && list->property("count").toInt() == 3; }, 20000));
	EXPECT_EQ(list->property("model").value<RowModel*>(), model.data());
	// Left, the page's tracks go with it.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "goBack", Q_ARG(QVariant, false)));
	w.settle(200);
	w.engine.collectGarbage();
	w.settle(100);
	w.library.rate(w.library.albumTracks()->value(0, "trackId").toLongLong(), 5);
	EXPECT_TRUE(model.isNull());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Somebody found by the search, or clicked under Listening, who has no album of their own (a guest
// on others', a composer, a conductor) has a page with what the library has of them: it was an
// artist's page without a name or albums, since that one lists album artists only.
TEST(Window, AGuestFoundHasAPageWithTheirTracks) {
	Music music("window-guest");
	qputenv("ARIETTA_CD_DRIVES", "");
	const auto flac = [&](const char* file, std::vector<std::pair<std::string, std::string>> tags) {
		tags.insert(tags.end(), {{"ALBUM", "Collection"}, {"ALBUMARTIST", "Silver Band"}, {"DATE", "1994"}});
		fs::create_directories(music.dir / "music/Collection");
		test_files::write_file("window-guest/music/Collection/" + std::string(file), test_files::flac_tagged(tags));
	};
	flac("one.flac", {{"TITLE", "One"}, {"ARTIST", "Solo Guest"}});
	flac("two.flac", {{"TITLE", "Two"}, {"ARTIST", "Silver Band"}, {"CONDUCTOR", "Baton Guest"}});
	flac("three.flac", {{"TITLE", "Three"}, {"ARTIST", "Silver Band"}, {"COMPOSER", "Paper Guest"}, {"WORK", "Suite"}});
	flac("four.flac", {{"TITLE", "Four"}, {"ARTIST", "Silver Band"}, {"COMPOSER", "Quill Guest"}, {"WORK", "Partita"}});
	qint64 solo = 0;
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
		for (const arietta::PersonRow& p : library.search("solo").people) solo = p.id;
	}
	ASSERT_GT(solo, 0);
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto found = [&](const char* word, const QString& name, bool from_here = false) {
		if (!from_here) ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
		w.settle(100);
		w.press(Qt::Key_F, Qt::ControlModifier);
		w.press(Qt::Key_A, Qt::ControlModifier);
		for (const char* c = word; *c; ++c) QTest::keyClick(w.target(), *c);
		QQuickItem* person = nullptr;
		ASSERT_TRUE(QTest::qWaitFor([&] { return (person = button_saying(w.window->contentItem(), name)) != nullptr; }, 5000)) << word;
		w.settle(200);
		person = button_saying(w.window->contentItem(), name);
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(person));
		w.settle(300);
	};
	const auto listed = [&](const char* role) {
		QStringList all;
		QQuickItem* list = shown_with(w.window->contentItem(), "keyRole");
		RowModel* model = list ? list->property("model").value<RowModel*>() : nullptr;
		if (model) for (const QVariant& t : model->values(QLatin1String(role))) all << t.toString();
		return all.join(QStringLiteral(", "));
	};
	found("solo", QStringLiteral("Solo Guest"));
	EXPECT_EQ(w.heading(), QStringLiteral("Tracks by Solo Guest"));
	EXPECT_EQ(listed("title"), QStringLiteral("One"));
	found("baton", QStringLiteral("Baton Guest"));
	EXPECT_EQ(w.heading(), QStringLiteral("Tracks by Baton Guest"));
	EXPECT_EQ(listed("title"), QStringLiteral("Two"));
	found("paper", QStringLiteral("Paper Guest"));
	EXPECT_EQ(w.heading(), QStringLiteral("Paper Guest"));
	EXPECT_EQ(listed("work"), QStringLiteral("Suite"));
	// Another composer found from there, and back.
	found("quill", QStringLiteral("Quill Guest"), true);
	EXPECT_EQ(w.heading(), QStringLiteral("Quill Guest"));
	EXPECT_EQ(listed("work"), QStringLiteral("Partita"));
	for (int back = 0; back < 4 && w.heading() != QStringLiteral("Paper Guest"); ++back) w.press(Qt::Key_Left, Qt::AltModifier);
	w.settle(200);
	EXPECT_EQ(w.heading(), QStringLiteral("Paper Guest"));
	EXPECT_EQ(listed("work"), QStringLiteral("Suite"));
	// On the phone's page, which has albums only: the album with a track of theirs.
	const QJsonObject on_the_phone = w.library.remoteArtist(solo);
	EXPECT_EQ(on_the_phone.value("name").toString(), QStringLiteral("Solo Guest"));
	EXPECT_EQ(on_the_phone.value("albums").toArray().size(), 1);
	// An album artist's page is as it was.
	found("silver", QStringLiteral("Silver Band"));
	EXPECT_EQ(w.heading(), QStringLiteral("Silver Band"));
	EXPECT_EQ(w.library.artistAlbums()->count(), 1);
	// Under Listening.
	{
		arietta::Library library(music.db.toStdString());
		arietta::TrackRow track;
		for (const arietta::TrackRow& t : library.search("One").tracks)
			if (t.title == "One") track = t;
		ASSERT_GT(track.id, 0);
		arietta::Library::Listen listen;
		listen.track = track.id;
		listen.at = QDateTime::currentSecsSinceEpoch() - 60;
		listen.seconds = 60;
		listen.counted = true;
		ASSERT_TRUE(library.add_listen(listen));
	}
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("listening"))));
	w.settle(300);
	QQuickItem* name = text_saying(w.window->contentItem(), QStringLiteral("Solo Guest"));
	ASSERT_NE(name, nullptr);
	QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, middle_of(name));
	w.settle(300);
	EXPECT_EQ(w.heading(), QStringLiteral("Tracks by Solo Guest"));
	EXPECT_EQ(listed("title"), QStringLiteral("One"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// What cannot be undone asks by a second press, and a double click, or a key held down, is one
// press: it took a library folder out, with every rating, play count and corrected name in it,
// before the question could be read.
TEST(Window, ADoubleClickOrAHeldKeyTakesNoFolderOut) {
	Music music("window-take-out-twice");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:library"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_EQ(w.library.folders().size(), 1);
	const auto button = [&](const char* text) { return button_saying(w.window->contentItem(), QLatin1String(text)); };
	ASSERT_NE(button("Take out"), nullptr);
	const QPoint at = middle_of(button("Take out"));
	QTest::mouseDClick(w.window, Qt::LeftButton, {}, at);
	w.settle(200);
	ASSERT_EQ(w.library.folders().size(), 1) << "the folder went at a double click";
	EXPECT_NE(button("Really take it out?"), nullptr);           // the question can be read
	// Pressed again and again too soon, it goes on waiting.
	for (int i = 0; i < 4; ++i) {
		QTest::qWait(300);
		QTest::mouseClick(w.window, Qt::LeftButton, {}, at);
	}
	w.settle(100);
	ASSERT_EQ(w.library.folders().size(), 1);
	// The question lapses after six seconds; a key held down asks it, and no more.
	for (const int key : {(int)Qt::Key_Space, (int)Qt::Key_Return}) {
		ASSERT_TRUE(QTest::qWaitFor([&] { return button("Take out") != nullptr; }, 9000));
		ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("button: Take out")); })) << w.focus().toStdString();
		hold_key(w, key, 1500);
		ASSERT_EQ(w.library.folders().size(), 1) << "the folder went while the key was held";
	}
	// Read, and meant.
	ASSERT_NE(button("Really take it out?"), nullptr);
	QTest::qWait(past_a_double_click());
	QTest::mouseClick(w.window, Qt::LeftButton, {}, middle_of(button("Really take it out?")));
	w.settle(200);
	EXPECT_TRUE(w.library.folders().isEmpty());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The same everywhere else: a preset, an equaliser's profile, a correction filter, a playlist, a long
// queue, a station. And what is asked about is what goes: with another profile chosen meanwhile the
// question was still there, and took that one's file.
TEST(Window, ADoubleClickTakesNothingElseAway) {
	Music music("window-twice-others");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	sized(w, 1280, 2600);                                            // tall, so that nothing has to be scrolled to
	const auto file = [&](const char* name, const test_files::Bytes& bytes) {
		std::ofstream((music.dir / name), std::ios::binary).write((const char*)bytes.data(), (std::streamsize)bytes.size());
		return QUrl::fromLocalFile(QString::fromStdString((music.dir / name).generic_string()));
	};
	const std::string curve = "Preamp: -3 dB\nFilter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4\n", other_curve = "Filter 1: ON PK Fc 2000 Hz Gain -2 dB Q 1.4\n";
	ASSERT_TRUE(w.playback.importEq(file("Phones A.txt", {curve.begin(), curve.end()})));
	ASSERT_TRUE(w.playback.importEq(file("Phones B.txt", {other_curve.begin(), other_curve.end()})));
	test_files::Bytes pcm(2 * 1024, 0);
	pcm[1] = 0x40;                                                   // one sample at half of full scale
	ASSERT_TRUE(w.playback.importCorrection({file("Room.wav", test_files::wav(1, 48000, 16, pcm))}));
	pcm[1] = 0x20;
	ASSERT_TRUE(w.playback.importCorrection({file("Study.wav", test_files::wav(1, 48000, 16, pcm))}));
	ASSERT_TRUE(w.playback.keepPreset(QStringLiteral("Evening")));
	const qint64 list = w.library.newPlaylist(QStringLiteral("Road trip"));
	ASSERT_GT(list, 0);
	ASSERT_TRUE(w.library.addStation(QStringLiteral("Night Waves"), QStringLiteral("http://127.0.0.1:9/night")));
	const qint64 album = w.library.albums()->value(0, "albumId").toLongLong();
	for (int i = 0; i < 25; ++i) w.playback.queueAlbum(album, false);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.queue()->count() > 20; }, 5000));
	w.settle(300);

	const auto presets = [&] { return (int)w.playback.property("presets").toList().size(); };
	const auto profiles = [&] { return (int)w.playback.eqProfiles().size(); };
	const auto filters = [&] { return (int)w.playback.corrections().size(); };
	// A button double-clicked, then pressed once more in earnest. (Of two that say the same, the lower one.)
	const auto places = [&](const QString& words) {
		std::vector<QQuickItem*> all;
		std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
			if (!item->isVisible()) return;
			if (item->property("strong").isValid() && item->property("choice").isValid() && item->property("text").toString() == words) all.push_back(item);
			for (QQuickItem* child : item->childItems()) walk(child);
		};
		walk(w.window->contentItem());
		std::sort(all.begin(), all.end(), [](QQuickItem* a, QQuickItem* b) { return a->mapToScene({}).y() < b->mapToScene({}).y(); });
		return all;
	};
	const auto twice = [&](const QString& words, const QString& question, bool lower, const std::function<int()>& count, const std::function<void()>& meanwhile = nullptr) {
		SCOPED_TRACE(words.toStdString());
		const std::vector<QQuickItem*> all = places(words);
		ASSERT_EQ(all.size(), lower ? 2u : 1u);
		const QPoint at = middle_of(all.back());
		ASSERT_GT(share_in_view(all.back()), 0.99);
		const int before = count();
		QTest::mouseDClick(w.window, Qt::LeftButton, {}, at);
		w.settle(200);
		EXPECT_EQ(count(), before) << "gone at a double click";
		EXPECT_EQ(places(question).size(), 1u);
		if (meanwhile) {
			// Something else is chosen while the question stands: it is asked anew.
			meanwhile();
			w.settle(200);
			EXPECT_EQ(places(question).size(), 0u) << "asked about one, and another would go";
			return;
		}
		QTest::qWait(past_a_double_click());
		QTest::mouseClick(w.window, Qt::LeftButton, {}, at);
		w.settle(200);
		EXPECT_EQ(count(), before == 50 ? 0 : before - 1) << "read, and meant";
	};
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "showSettings", Q_ARG(QVariant, QStringLiteral("sound"))));
	w.settle(400);
	const QString forget = QStringLiteral("Forget this one"), sure = QStringLiteral("Really forget it?");
	twice(QStringLiteral("Take it away"), QStringLiteral("Really take it away?"), false, presets);
	const QString filter = w.playback.correctionName(), curve_name = w.playback.eqName();
	twice(forget, sure, true, filters, [&] { w.playback.chooseCorrection(filter == QStringLiteral("Room") ? QStringLiteral("Study") : QStringLiteral("Room")); });
	twice(forget, sure, true, filters);
	EXPECT_EQ(w.playback.corrections(), QStringList{filter});
	twice(forget, sure, false, profiles, [&] { w.playback.chooseEq(curve_name == QStringLiteral("Phones A") ? QStringLiteral("Phones B") : QStringLiteral("Phones A")); });
	twice(forget, sure, false, profiles);
	EXPECT_EQ(w.playback.eqProfiles(), QStringList{curve_name});
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openPlaylist", Q_ARG(QVariant, QVariant::fromValue(list))));
	w.settle(300);
	twice(QStringLiteral("Remove"), QStringLiteral("Really remove it?"), false, [&] { return w.library.playlists()->count(); });
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("queue"))));
	w.settle(300);
	ASSERT_EQ(w.playback.queue()->count(), 50);
	twice(QStringLiteral("Clear"), QStringLiteral("Really clear it?"), false, [&] { return w.playback.queue()->count(); });
	// The record of what was listened to: "Forget it" comes where the question was asked.
	{
		arietta::Library beside(music.db.toStdString());
		arietta::Library::Listen listen;
		listen.track = w.library.albumTracks()->value(0, "trackId").toLongLong();
		if (listen.track == 0) listen.title = "Something heard";
		listen.seconds = 60;
		listen.counted = true;
		ASSERT_TRUE(beside.add_listen(listen));
	}
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("listening"))));
	w.settle(300);
	const auto shown_at = [&](const QString& words) {
		const std::vector<QQuickItem*> all = places(words);
		return all.empty() ? QRectF() : all[0]->mapRectToScene(QRectF(0, 0, all[0]->width(), all[0]->height()));
	};
	const QRectF question = shown_at(QStringLiteral("Forget what was listened to"));
	ASSERT_FALSE(question.isEmpty());
	QTest::mouseClick(w.window, Qt::LeftButton, {}, question.center().toPoint());
	w.settle(200);
	const QRectF both = question.intersected(shown_at(QStringLiteral("Forget it")));
	ASSERT_FALSE(both.isEmpty());                                    // (else there is nothing to look at here)
	QTest::qWait(past_a_double_click());
	QTest::mouseClick(w.window, Qt::LeftButton, {}, shown_at(QStringLiteral("No")).center().toPoint());
	w.settle(200);
	QTest::qWait(past_a_double_click());
	click_twice(w, both.center().toPoint());
	w.settle(200);
	EXPECT_EQ(w.library.own().listens(10).size(), 1u) << "the record went at a double click";
	QTest::qWait(past_a_double_click());
	QTest::mouseClick(w.window, Qt::LeftButton, {}, shown_at(QStringLiteral("Forget it")).center().toPoint());
	w.settle(200);
	EXPECT_EQ(w.library.own().listens(10).size(), 0u);
	// A station, by the word on its row.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("radio"))));
	w.settle(300);
	QQuickItem* station = text_saying(w.window->contentItem(), QStringLiteral("Night Waves"));
	ASSERT_NE(station, nullptr);
	QTest::mouseMove(w.window, middle_of(station));
	w.settle(100);
	QQuickItem* word = text_saying(w.window->contentItem(), QStringLiteral("forget"));
	ASSERT_NE(word, nullptr);
	QTest::mouseMove(w.window, middle_of(word));
	QTest::mouseDClick(w.window, Qt::LeftButton, {}, middle_of(word));
	w.settle(200);
	ASSERT_EQ(w.library.stations()->count(), 1) << "the station went at a double click";
	word = text_saying(w.window->contentItem(), QStringLiteral("really forget?"));
	ASSERT_NE(word, nullptr);
	QTest::qWait(past_a_double_click());
	QTest::mouseClick(w.window, Qt::LeftButton, {}, middle_of(word));
	w.settle(200);
	EXPECT_EQ(w.library.stations()->count(), 0);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

namespace {

// A CD in the drive (a disc image without names of its own) and MusicBrainz's answer about it, as
// the program has them: Discs and Lookup, a catalogue that answers on this computer.
struct CdInTheWindow {
	cd_test::Disc image;
	QString id;
	FakeCatalogue catalogue;
	QByteArray said;
	std::unique_ptr<Lookup> lookup;
	std::unique_ptr<Discs> discs;
	Window& w;
	int offered = 2;

	CdInTheWindow(Window& window, const std::string& name) : w(window) {
		image = cd_test::write_disc(name, std::vector<cd_test::Track>(8, cd_test::Track{"", "", 330}));
		arietta::CdDisc disc;
		if (!arietta::read_cd(image.cue, disc)) ADD_FAILURE() << "the disc image cannot be read";
		id = QString::fromStdString(disc.id);
		catalogue.answer = [this](const QString& path) -> std::pair<int, QByteArray> {
			if (path.startsWith("/ws/2/discid/")) return {200, said};
			return {404, "{\"error\": \"Not Found\"}"};
		};
	}
	// An edition as MusicBrainz's web service gives it (?inc=...+labels&fmt=json).
	QString edition(const char* rel, const char* title, const char* artist, const char* year, const char* country, const char* label, const QString& disc_id, int off_ms) const {
		QString tracks;
		for (int i = 1; i <= 8; ++i) tracks += QStringLiteral("%1{\"position\": %2, \"title\": \"Movement %2\", \"length\": %3}").arg(i > 1 ? ", " : "").arg(i).arg(4400 + off_ms);
		return QStringLiteral(R"json({"id": "%1", "title": "%2", "status": "Official", "date": "%4", "country": "%5",
			"artist-credit": [{"name": "%3"}], "release-group": {"id": "rg-%1"}, "label-info": [{"label": {"name": "%6"}}],
			"media": [{"position": 1, "format": "CD", "track-count": 8, "discs": [{"id": "%7"}], "tracks": [%8]}]})json")
		    .arg(QLatin1String(rel), QLatin1String(title), QLatin1String(artist), QLatin1String(year), QLatin1String(country), QLatin1String(label), disc_id, tracks);
	}
	void unknown() {
		said = ("{\"releases\": [" + edition("rel-a", "Best Of The Kitchen Orchestra", "The Kitchen Orchestra", "1994", "JP", "Sunrise Records", "anotherDisc1", 5200) + ", "
		        + edition("rel-b", "Evening Songs", "Some Quartet", "2001", "DE", "Another Label", "anotherDisc2", 6600) + "]}").toUtf8();
	}
	void known() {
		said = ("{\"releases\": [" + edition("rel-a", "Concerts for Piano and Orchestra Nos. 20, 21 and 23", "The Example Philharmonic", "1987", "DE", "The Example Label for Old and New Music", id, 100) + ", "
		        + edition("rel-b", "Concerts for Piano and Orchestra Nos. 20, 21 and 23", "The Example Philharmonic", "1987", "US", "Example Label", id, 100) + "]}").toUtf8();
	}
	// Every album has a picture: a blue one.
	void with_picture() {
		QImage blue(64, 64, QImage::Format_RGB32);
		blue.fill(QColor(QStringLiteral("#1A4FC0")));
		QByteArray bytes;
		QBuffer buffer(&bytes);
		buffer.open(QIODevice::WriteOnly);
		blue.save(&buffer, "PNG");
		catalogue.answer = [this, bytes](const QString& path) -> std::pair<int, QByteArray> {
			if (path.startsWith("/ws/2/discid/")) return {200, said};
			if (path.startsWith("/caa/")) return {200, bytes};
			return {404, "{\"error\": \"Not Found\"}"};
		};
	}
	// A disc MusicBrainz does not know, and so many albums it might be.
	void unknown_among(int albums) {
		QString all;
		for (int i = 0; i < albums; ++i)
			all += (i ? ", " : "") + edition(("rel-" + std::to_string(i)).c_str(), ("Some Album " + std::to_string(i)).c_str(), "Some Quartet", "2001", "DE", "Another Label", QStringLiteral("anotherDisc%1").arg(i), 5200 + 100 * i);
		said = ("{\"releases\": [" + all + "]}").toUtf8();
		offered = albums;
	}
	// In the drive, looked up, its page opened.
	void shown() {
		lookup = std::make_unique<Lookup>(&w.library, QDir::tempPath() + QStringLiteral("/arietta-window-cd"));
		lookup->setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
		lookup->setPause(0);
		qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
		discs = std::make_unique<Discs>(&w.playback, lookup.get(), QString(), true);
		w.engine.rootContext()->setContextProperty(QStringLiteral("discs"), discs.get());
		w.discs.lookNow();                               // (the window's own, which asks nobody: its notice now, not later)
		discs->lookNow();
		EXPECT_TRUE(discs->present());
		EXPECT_TRUE(QTest::qWaitFor([&] { return !discs->lookingUp() && discs->editions().size() == offered; }, 10000))
		    << (discs->present() ? "the disc is there" : "the disc is gone") << "; " << discs->state().toStdString() << (discs->lookingUp() ? " still asking" : "") << "; "
		    << discs->said().toStdString() << "; " << discs->editions().size() << " albums of " << offered << "; the catalogue was asked " << catalogue.asked.size() << " times";
		QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("disc")));
		w.settle(250);
	}
	~CdInTheWindow() {
		w.engine.rootContext()->setContextProperty(QStringLiteral("discs"), &w.discs);
		discs.reset();
		lookup.reset();
		qputenv("ARIETTA_CD_DRIVES", "");
		fs::remove(image.cue);
		fs::remove(fs::path(image.cue).replace_extension(".bin"));
	}
};

}  // namespace

// Every button and choice of the CD's page is in view when the keys come to it, also in a window of
// the least size: the column beside the tracks did not scroll, and what names the disc lay under
// the player's bar at the size of a first start. In every size "Play" and "Rip" are seen at once.
// And nothing in the column is cut off at its side, in any language (German words held it wider than
// it is shown: half a button and the end of the title were gone).
TEST(Window, EverythingOnTheCdsPageIsReached) {
	Music music("window-cd-page");
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const bool known : {false, true}) {
		SCOPED_TRACE(known ? "a disc MusicBrainz knows in two editions" : "a disc MusicBrainz does not know");
		Window w(music, QStringLiteral("albums"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		CdInTheWindow cd(w, known ? "window-cd-known" : "window-cd-unknown");
		if (known) cd.known();
		else cd.unknown();
		cd.shown();
		for (const auto& [language, width, height] : {std::tuple{"en", 1280, 800}, {"en", 1280, 720}, {"en", 900, 560}, {"de", 1280, 800}, {"de", 900, 560}, {"hr", 1280, 800}, {"hr", 900, 560}}) {
			SCOPED_TRACE(std::string(language) + ", " + std::to_string(width) + " x " + std::to_string(height));
			w.languages.choose(QLatin1String(language));
			// (Opened anew, so that nothing has been scrolled.)
			ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
			ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("disc"))));
			sized(w, width, height);
			w.playback.dismissMessage();
			QMetaObject::invokeMethod(w.window, "keysOff");
			w.settle(100);
			for (const char* word : {"Play", "Rip"}) {
				const QQuickItem* button = button_saying(w.window->contentItem(), QCoreApplication::translate("DiscPage", word));
				ASSERT_NE(button, nullptr) << word;
				EXPECT_GT(share_in_view(button), 0.99) << word << " is out of view before anything is scrolled";
			}
			// The whole width of all that says something beside the tracks, and of the words in the choice.
			const std::function<void(QQuickItem*, bool, int)> walk = [&](QQuickItem* item, bool on_the_page, int choice) {
				if (!item->isVisible() || item->property("keyRole").isValid()) return;
				on_the_page = on_the_page || item->inherits("QQuickStackView");
				if (item->property("menuWidth").isValid()) choice = (int)item->width();
				const bool says = item->inherits("QQuickText") || item->property("strong").isValid() || item->property("menuWidth").isValid();
				if (on_the_page && says && item->width() > 0) {
					const QRectF all = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
					QRectF seen = all;
					for (const QQuickItem* p = item->parentItem(); p; p = p->parentItem())
						if (p->clip()) {
							const QRectF in = p->mapRectToScene(QRectF(0, 0, p->width(), p->height()));
							seen = QRectF(QPointF(std::max(seen.left(), in.left()), seen.top()), QPointF(std::min(seen.right(), in.right()), seen.bottom()));
						}
					EXPECT_GT(seen.width(), all.width() - 0.5) << item->property("text").toString().toStdString() << " is cut off at its side";
					if (choice > 0 && item->inherits("QQuickText")) EXPECT_LE(item->x() + item->width(), choice - 26) << "the words lie over the arrow";
				}
				for (QQuickItem* child : item->childItems()) walk(child, on_the_page, choice);
			};
			walk(w.window->contentItem(), false, 0);
			std::set<QQuickItem*> seen;
			int buttons = 0;
			for (int i = 0; i < 120; ++i) {
				w.press(Qt::Key_Tab);
				QQuickItem* on = w.window->activeFocusItem();
				if (!on || !seen.insert(on).second) break;
				bool here = false;
				for (QQuickItem* p = on; p; p = p->parentItem()) here = here || p->inherits("QQuickStackView");
				const QString what = w.focus();
				if (!here || !(what.startsWith(QStringLiteral("button")) || what.startsWith(QStringLiteral("choice")))) continue;
				++buttons;
				EXPECT_GT(share_in_view(on), 0.99) << what.toStdString() << " is out of view";
			}
			EXPECT_GE(buttons, 7) << "Tab did not come to the page's buttons";
		}
		EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	}
}

// A CD's page looks as an album's does: its name in the head, the title large, the picture as wide as an album's; and
// the window takes the colour of the disc's own picture there, also when the names and the picture come only then.
TEST(Window, TheCdsPageIsAsAnAlbumsAndInItsColour) {
	Music music("window-cd-look");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QObject* theme = w.engine.singletonInstance<QObject*>("Arietta", "Theme");
	const auto tone = [&] { return theme->property("tone").value<QVector3D>().length(); };
	const auto comes_to = [&](double length) { return QTest::qWaitFor([&] { return std::abs(tone() - length) < 0.002; }, 5000); };
	sized(w, 1280, 800);
	CdInTheWindow cd(w, "window-cd-look");
	cd.known();
	cd.with_picture();
	cd.shown();
	EXPECT_EQ(w.heading(), QStringLiteral("CD"));
	ASSERT_TRUE(QTest::qWaitFor([&] { return !cd.discs->pictureFile().isEmpty(); }, 5000));
	const double whole = tone_of(QImage(cd.discs->pictureFile())).length();
	ASSERT_GT(whole, 0.3);
	EXPECT_TRUE(comes_to(whole)) << tone();                          // (nothing plays: it is the disc's own)
	// On the pages of the disc over it too, and gone with them.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openRip"));
	w.settle(500);
	EXPECT_TRUE(comes_to(whole)) << tone();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
	EXPECT_TRUE(comes_to(0)) << tone();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The small picture of what plays leads to where it is from: an album's to its album, a CD's to the CD, with the song
// in view; and where the disc is in no drive any more, to "Now playing". So do the mini player's and the large one.
TEST(Window, ThePictureOfWhatPlaysLeadsToItsCd) {
	Music music("window-cd-cover");
	qputenv("ARIETTA_CD_DRIVES", "");
	const cd_test::Disc image = cd_test::write_disc("window-cd-cover", std::vector<cd_test::Track>(24, cd_test::Track{"Piece", "", 160}), "A Long Disc", "Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	Window w(music, QStringLiteral("home"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	sized(w, 1280, 720);
	w.discs.lookNow();
	ASSERT_TRUE(w.discs.present());
	const auto place = [&] { return w.window->property("place").toString(); };
	// Pressed by the pointer, in the middle of the button of that name.
	const auto press_on = [&](QQuickWindow* in, const QString& name) {
		QQuickItem* button = nullptr;
		std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
			if (!item || button || !item->isVisible()) return;
			QAccessibleInterface* a = QAccessible::queryAccessibleInterface(item);
			if (a && a->isValid() && item->isEnabled() && a->role() == QAccessible::Button && a->text(QAccessible::Name) == name && item->width() > 0) button = item;
			for (QQuickItem* child : item->childItems()) look(child);
		};
		look(in->contentItem());
		if (button) QTest::mouseClick(in, Qt::LeftButton, Qt::NoModifier, button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint());
		w.settle(300);
		return button != nullptr;
	};
	w.discs.play(20);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.discTrack() == 20; }, 8000));
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	w.settle();
	ASSERT_TRUE(press_on(w.window, QStringLiteral("Open the CD")));
	EXPECT_EQ(place(), QStringLiteral("disc"));
	QQuickItem* list = nullptr;
	for (QQuickItem* item : w.window->findChildren<QQuickItem*>())
		if (item->isVisible() && item->inherits("QQuickListView") && item->property("count").toInt() == 24) list = item;
	ASSERT_NE(list, nullptr);
	EXPECT_EQ(list->property("currentIndex").toInt(), 20);
	const auto* song = list->property("currentItem").value<QQuickItem*>();
	ASSERT_NE(song, nullptr);
	EXPECT_GT(share_in_view(song), 0.99);
	// The album's name beside it, by the keys.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("home"))));
	w.settle();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Open the CD A Long Disc"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_EQ(place(), QStringLiteral("disc"));
	// From "Now playing", and its first step ("the file").
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("now"))));
	w.settle(300);
	ASSERT_TRUE(press_on(w.window, w.playback.sourceWords()));
	EXPECT_EQ(place(), QStringLiteral("disc"));
	// From the mini player.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("home"))));
	w.desktop.setMini(true);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.mini->isVisible() && !w.window->isVisible(); }, 3000));
	w.settle();
	ASSERT_TRUE(press_on(w.mini, QStringLiteral("Open the CD")));
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.window->isVisible(); }, 3000));
	EXPECT_EQ(place(), QStringLiteral("disc"));
	// Taken out: its page has nothing to show, "Now playing" has.
	qputenv("ARIETTA_CD_DRIVES", "");
	w.discs.lookNow();
	ASSERT_FALSE(w.discs.present());
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("home"))));
	w.settle();
	ASSERT_TRUE(press_on(w.window, QStringLiteral("Now playing")));
	EXPECT_EQ(place(), QStringLiteral("now"));
	// An album's picture opens the album, as ever.
	w.playback.playAlbum(1, 0);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.albumId() > 0; }, 5000));
	w.playback.togglePause();
	w.settle();
	ASSERT_TRUE(press_on(w.window, QStringLiteral("Open the album")));
	EXPECT_EQ(w.library.album().value(QStringLiteral("albumId")).toLongLong(), w.playback.albumId());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
	for (const char* end : {".cue", ".bin"}) fs::remove(fs::path(image.cue).replace_extension(end));
}

// The name at the top leads to Home, by the pointer and by the keys.
TEST(Window, TheNameAtTheTopLeadsHome) {
	Music music("window-logo");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	const auto place = [&] { return w.window->property("place").toString(); };
	QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(60, 30));
	w.settle();
	EXPECT_EQ(place(), QStringLiteral("home"));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("queue"))));
	w.settle();
	ASSERT_TRUE(w.tab_to(QStringLiteral("button: Arietta, to the home page"))) << w.focus().toStdString();
	w.press(Qt::Key_Space);
	EXPECT_EQ(place(), QStringLiteral("home"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The bar has the way to the device in a word or two and the device's name, which alone may be cut; the whole line is
// what a screen reader says of it. "Now playing" is laid out alike whether it shows the way or the song's words.
TEST(Window, TheWayInShortInTheBarAndOnePanelBesideTheTrack) {
	Music music("window-short-way");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	EXPECT_EQ(w.playback.pathShort(), QString());
	w.playback.playAlbum(1, 0);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && !w.playback.pathText().isEmpty(); }, 5000));
	w.playback.togglePause();
	w.settle(200);
	const int before = (int)w.playback.pathStages().size();
	const auto words = [&](int changes) { return changes == 0 ? QStringLiteral("sent unchanged") : changes == 1 ? QStringLiteral("1 change") : QStringLiteral("%1 changes").arg(changes); };
	EXPECT_EQ(w.playback.pathShort(), words(before)) << w.playback.pathText().toStdString();
	ASSERT_TRUE(w.playback.newEq(QStringLiteral("Phones")));
	w.playback.setEqBand(0, QStringLiteral("bell"), 1000, -6, 1.4, true);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.pathStages().size() == before + 1; }, 5000)) << w.playback.pathText().toStdString();
	EXPECT_EQ(w.playback.pathShort(), words(before + 1));
	w.settle(100);
	auto* line = w.window->findChild<QQuickItem*>(QStringLiteral("pathLine"));
	ASSERT_NE(line, nullptr);
	QString shown;
	for (const QQuickItem* child : line->childItems()) {
		if (!child->inherits("QQuickText")) continue;
		shown += child->property("text").toString();
	}
	EXPECT_EQ(shown, w.playback.pathShort() + QStringLiteral("  ·  ") + w.playback.pathDevice());
	bool said = false;
	for (QQuickItem* child : line->childItems())
		if (QAccessibleInterface* a = QAccessible::queryAccessibleInterface(child); a && a->isValid()) said = said || a->text(QAccessible::Description).startsWith(w.playback.pathText());
	EXPECT_TRUE(said) << "the whole line is not said";
	// The panel.
	for (const QSize& size : {QSize(2560, 1400), QSize(1920, 1050), QSize(1280, 800), QSize(900, 560)}) {
		SCOPED_TRACE(size.width());
		w.window->resize(size);
		double widths[2] = {};
		for (const bool lyrics : {false, true}) {
			auto* panel = w.window->findChild<QQuickItem*>(QStringLiteral("besideTrack"));
			ASSERT_NE(panel, nullptr);
			ASSERT_TRUE(QMetaObject::invokeMethod(panel->parentItem(), "chooseWords", Q_ARG(QVariant, lyrics)));
			w.settle(150);
			EXPECT_EQ(panel->parentItem()->property("showWords").toBool(), lyrics);
			widths[lyrics] = panel->width();
		}
		EXPECT_GE(widths[0], 270);
		EXPECT_EQ(widths[0], widths[1]);
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The way to a player elsewhere on the network, in the language of the window: made of facts, so none of the engine's
// English is left on the page. What is certain is said first, what nobody here can see once.
// (ARIETTA_TEST_PICTURES=FOLDER keeps a picture of the page in each language.)
TEST(Window, TheWayToAPlayerOnTheNetworkIsSaidInTheWindowsLanguage) {
	Music music("window-network-way");
	qputenv("ARIETTA_CD_DRIVES", "");
	fake::Renderer device({.name = "Shelf Player"});
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	std::vector<uint8_t> noise(44100 * 4 * 60);
	for (size_t i = 0; i < noise.size(); ++i) noise[i] = (uint8_t)(i * 7 + i / 311 % 13);
	const QUrl file = QUrl::fromLocalFile(QString::fromStdString(test_files::write_file("window-network-way.wav", test_files::wav(2, 44100, 16, noise))));
	w.playback.chooseOutput(QStringLiteral("network"), QString::fromStdString(device.description()));
	w.playback.open({file});
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.position() > 0.3; }, 8000)) << w.playback.message().toStdString();
	struct Said {
		const char *language, *way, *why, *louder;
	};
	const Said all[] = {
	    {"en", "every sample unchanged to Shelf Player over the network (WAV, 44.1 kHz, 16 bits); its own program plays it from there, and may change the rate or the level, which cannot be seen from here",
	     "The bars are lit when the device gets exactly what is in the file. The player is sent exactly that. What it hands to its loudspeakers only the player knows, so they are not lit.", "to Shelf Player over the network (WAV, 44.1 kHz, 16 bits, with dither); "},
	    {"de", "jedes Sample unverändert über das Netzwerk an Shelf Player (WAV, 44,1 kHz, 16 Bit); dort spielt es dessen eigenes Programm ab und kann dabei Abtastrate oder Pegel ändern, was von hier aus nicht zu sehen ist",
	     "Die Balken leuchten, wenn das Gerät genau das bekommt, was in der Datei steht. Der Player bekommt genau das. Was er an seine Lautsprecher weitergibt, weiß nur er selbst, darum leuchten sie nicht.", "über das Netzwerk an Shelf Player (WAV, 44,1 kHz, 16 Bit, mit Dither); "},
	    {"hr", "svaki uzorak nepromijenjen putuje mrežom do reproduktora Shelf Player (WAV, 44,1 kHz, 16 bita); tamo ga reproducira njegov vlastiti program, koji može promijeniti frekvenciju uzorkovanja ili razinu, a to se odavde ne vidi",
	     "Trake su upaljene kad uređaj dobiva točno ono što je u datoteci. Reproduktor dobiva točno to. Što prosljeđuje svojim zvučnicima, zna samo on, pa nisu upaljene.", "mrežom do reproduktora Shelf Player (WAV, 44,1 kHz, 16 bita, uz dither); "}};
	for (const Said& said : all) {
		SCOPED_TRACE(said.language);
		w.languages.choose(QString::fromLatin1(said.language));
		w.settle(400);
		EXPECT_EQ(w.playback.devicePath(), QString::fromUtf8(said.way));
		EXPECT_EQ(w.playback.exactWhy(), QString::fromUtf8(said.why));
		EXPECT_EQ(w.playback.pathWords(), QString::fromUtf8(said.way));
		EXPECT_TRUE(w.playback.pathText().startsWith("every sample unchanged to Shelf Player")) << "the engine's own, for the command line";
		// (On the page a number stays with its unit.)
		EXPECT_NE(shown_item(w.window->contentItem(), [&](QQuickItem* i) { return i->inherits("QQuickText") && i->property("text").toString().replace(QChar(0xA0), QChar(' ')) == QString::fromUtf8(said.way); }), nullptr) << "not on the page";
		EXPECT_FALSE(w.playback.bitPerfect());
		if (const QByteArray to = qgetenv("ARIETTA_TEST_PICTURES"); !to.isEmpty()) EXPECT_TRUE(w.window->grabWindow().save(QString::fromLocal8Bit(to) + QStringLiteral("/now-network-") + QLatin1String(said.language) + QStringLiteral(".png")));
	}
	w.playback.setVolumeDb(-6);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.pathShort() != QString() && !w.playback.ownVolume().isEmpty(); }, 8000));
	for (const Said& said : all) {
		SCOPED_TRACE(said.language);
		w.languages.choose(QString::fromLatin1(said.language));
		w.settle(200);
		EXPECT_TRUE(w.playback.devicePath().startsWith(QString::fromUtf8(said.louder))) << w.playback.devicePath().toStdString();
		EXPECT_FALSE(w.playback.exactWhy().contains(w.playback.devicePath()));
	}
	w.languages.choose(QStringLiteral("en"));
	w.playback.stop();
	// What it is sent at the most is chosen beside the output, for such a player alone.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "showSettings", Q_ARG(QVariant, QStringLiteral("output"))));
	w.settle(300);
	EXPECT_NE(text_saying(w.window->contentItem(), QStringLiteral("Network player: sent at most")), nullptr);
	EXPECT_NE(text_saying(w.window->contentItem(), QStringLiteral("48 kHz, 16 bits")), nullptr);
	w.playback.chooseOutput(QStringLiteral("none"), QString());
	w.settle(200);
	EXPECT_EQ(text_saying(w.window->contentItem(), QStringLiteral("Network player: sent at most")), nullptr);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

#ifdef ARIETTA_FAKE_ALSA_PLUGIN
// Everything "Now playing", the bar and the mini player show of the way is in the window's language (path_words.h), while
// the line for the command line and the phone stays the engine's. Six channels at 96 kHz through an equaliser and
// crossfeed to a stand-in of two channels and 16 bits, turned down: most of what can happen at once.
TEST(Window, TheSignalPathIsSaidInTheWindowsLanguage) {
	Music music("window-path-words");
	qputenv("ARIETTA_CD_DRIVES", "");
	FakeDevices devices("window-path-words", "pcm.arietta_fake_words { type arietta_fake  rates [ 44100 48000 ]  formats [ S16_LE ]  calls_itself \"Example DAC\" }\n");
	const fs::path profile = music.dir / "Phones ParametricEQ.txt";
	{
		const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 1000 Hz Gain 2.0 dB Q 1.40\nFilter 2: ON PK Fc 4000 Hz Gain -1.0 dB Q 1.00\n";
		std::FILE* f = std::fopen(profile.generic_string().c_str(), "wb");
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	}
	std::vector<uint8_t> quiet(96000 * 6 * 3 * 40);
	for (size_t i = 0; i < quiet.size(); i += 3) quiet[i] = (uint8_t)(i * 7 + i / 311 % 13);        // the lowest bits only
	const QUrl file = QUrl::fromLocalFile(QString::fromStdString(test_files::write_file("window-path-words.wav", test_files::wav(6, 96000, 24, quiet))));
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.chooseOutput(QStringLiteral("alsa"), QStringLiteral("arietta_fake_words"));
	ASSERT_TRUE(w.playback.importEq(QUrl::fromLocalFile(QString::fromStdString(profile.generic_string()))));
	w.playback.setCrossfeed(2);
	w.playback.setLevelMode(2);
	w.playback.setVolumeDb(-6);
	w.playback.open({file});
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing() && w.playback.position() > 0.3 && w.playback.pathStages().size() >= 4 && w.playback.devicePath().contains(QStringLiteral("volume")); }, 10000))
	    << w.playback.message().toStdString() << " / " << w.playback.pathText().toStdString();
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.paused(); }, 3000));
	const QString engine = w.playback.pathText(), source = w.playback.sourceText();
	ASSERT_EQ(w.playback.pathKinds(), (QStringList{QStringLiteral("downmix"), QStringLiteral("eq"), QStringLiteral("crossfeed"), QStringLiteral("resample")})) << engine.toStdString();
	struct Expected {
		const char* language;
		const char* file;
		std::vector<const char*> stages;
		const char* volume;
		const char* device;
		const char* not_levelled;      // the step on the page
		const char* why;               // how the sentence about the bars begins
		const char* changes;           // in the bar
	};
	const std::vector<Expected> all{
	    {"en", "PCM_S24LE · 24-bit / 96 kHz · 6 ch (taken as 5.1)",
	     {"5.1 mixed down to stereo by Arietta (without the bass effects channel, 7.7 dB lower so that it cannot clip)", "equalised by Arietta (\"Phones\", 2 filters, 3.0 dB lower so that what it raises cannot clip)",
	      "crossfeed by Arietta (medium: 700 Hz, 6.0 dB; played 0.8 dB lower to make room for it)", "96 kHz resampled to 48 kHz by Arietta (flat to 21.8 kHz, nothing above 24 kHz)"},
	     "volume -6.0 dB",
	     "48 kHz to arietta_fake_words; not bit-perfect: \"arietta_fake_words\" is not a sound device but a filter or virtual output; volume -6.0 dB by Arietta, with noise-shaped dither to 16 bits; not checked yet: what ALSA's plugin “Example DAC” does with the samples",
	     "not levelled: its loudness is not known", "The bars are lit when the device gets exactly what is in the file. Not here: Arietta changes the sound on its way (5.1 mixed down to stereo by Arietta (", "6 changes"},
	    {"de", "PCM_S24LE · 24 Bit / 96 kHz · 6 Kan. (als 5.1 genommen)",
	     {"5.1 von Arietta auf Stereo heruntergemischt (ohne den Basskanal, 7,7 dB leiser, damit nichts übersteuert)", "Ariettas Equalizer („Phones“, 2 Filter, 3,0 dB leiser, damit nichts übersteuert, was angehoben wird)",
	      "Ariettas Crossfeed (mittel: 700 Hz, 6,0 dB; dafür 0,8 dB leiser gespielt)", "96 kHz von Arietta auf 48 kHz umgerechnet (linear bis 21,8 kHz, nichts über 24 kHz)"},
	     "Lautstärke -6,0 dB",
	     "48 kHz an arietta_fake_words; nicht bitgenau: „arietta_fake_words“ ist kein Audiogerät, sondern ein Filter oder eine virtuelle Ausgabe; Ariettas Lautstärke -6,0 dB, mit rauschgeformtem Dither auf 16 Bit; noch nicht geprüft: was das ALSA-Plugin „Example DAC“ mit den Samples macht",
	     "nicht angeglichen: seine Lautheit ist nicht bekannt", "Die Balken leuchten, wenn das Gerät genau das bekommt, was in der Datei steht. Hier nicht: Arietta verändert den Ton unterwegs (5.1 von Arietta auf Stereo heruntergemischt (", "6 Änderungen"},
	    {"hr", "PCM_S24LE · 24 bita / 96 kHz · 6 kan. (kao 5.1)",
	     {"Arietta miješa 5.1 u stereo (bez bas kanala, 7,7 dB tiše, da se zvuk ne bi izobličio)", "Ariettin ekvilizator („Phones“, 2 filtra, 3,0 dB tiše, da se ne bi izobličilo ono što pojačava)", "Ariettin crossfeed (srednji: 700 Hz, 6,0 dB; zbog toga svira 0,8 dB tiše)",
	      "Arietta preračunava 96 kHz na 48 kHz (bez slabljenja do 21,8 kHz, ništa iznad 24 kHz)"},
	     "glasnoća -6,0 dB",
	     "48 kHz na izlaz arietta_fake_words; nije bit-perfect: „arietta_fake_words“ nije zvučni uređaj, nego filtar ili virtualni izlaz; Ariettina glasnoća -6,0 dB, uz dither s oblikovanjem šuma na 16 bita; još nije provjereno: što ALSA-in dodatak „Example DAC“ radi s uzorcima",
	     "glasnoća nije izjednačena: ne zna se koliko je pjesma glasna", "Trake su upaljene kad uređaj dobiva točno ono što je u datoteci. Ovdje ne: Arietta usput mijenja zvuk (Arietta miješa 5.1 u stereo (", "6 promjena"}};
	// (On the page a number stays with its unit; a minus sign is the language's own.)
	const auto plain = [](QString text) { return text.replace(QChar(0xA0), QLatin1Char(' ')).replace(QChar(0x2212), QLatin1Char('-')); };
	const auto shown = [&](QQuickWindow* window, const QString& text) {
		return shown_item(window->contentItem(), [&](QQuickItem* i) { return i->inherits("QQuickText") && plain(i->property("text").toString()) == text; }) != nullptr;
	};
	for (const Expected& said : all) {
		SCOPED_TRACE(said.language);
		w.languages.choose(QString::fromLatin1(said.language));
		sized(w, 1920, 1080);
		w.settle(400);
		if (const QByteArray to = qgetenv("ARIETTA_TEST_PICTURES"); !to.isEmpty())
			for (const auto& [width, height] : {std::pair{900, 560}, {1920, 1080}}) {
				sized(w, width, height);
				w.settle(200);
				EXPECT_TRUE(w.window->grabWindow().save(QString::fromLocal8Bit(to) + QStringLiteral("/now-words-%1-%2.png").arg(QLatin1String(said.language)).arg(width)));
			}
		std::vector<QString> steps{QString::fromUtf8(said.file)};
		for (const char* stage : said.stages) steps.push_back(QString::fromUtf8(stage));
		steps.push_back(QString::fromUtf8(said.volume));
		steps.push_back(QString::fromUtf8(said.device));
		steps.push_back(QString::fromUtf8(said.not_levelled));
		for (const QString& step : steps) EXPECT_TRUE(shown(w.window, step)) << "not on the page: " << step.toStdString();
		QStringList way;
		for (size_t i = 1; i <= said.stages.size(); ++i) way << steps[i];
		way << QString::fromUtf8(said.not_levelled) << QString::fromUtf8(said.device);
		EXPECT_EQ(plain(w.playback.pathWords()).toStdString(), way.join(QStringLiteral("; ")).toStdString());
		EXPECT_TRUE(plain(w.playback.exactWhy()).startsWith(QString::fromUtf8(said.why))) << w.playback.exactWhy().toStdString();
		EXPECT_EQ(w.playback.pathShort(), QString::fromUtf8(said.changes));
		// What is asked for from elsewhere stays the engine's.
		EXPECT_EQ(w.playback.pathText(), engine);
		EXPECT_EQ(w.playback.sourceText(), source);
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}
#endif

// The list "Is it one of these?" says which albums it offers: their editions' words took all of its
// width, and no row had a title.
TEST(Window, TheAlbumsOfferedForACdSayWhichTheyAre) {
	Music music("window-cd-guesses");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	CdInTheWindow cd(w, "window-cd-guesses-disc");
	cd.unknown();
	cd.shown();
	for (const auto& [width, height] : {std::pair{1920, 1080}, {900, 560}}) {
		SCOPED_TRACE(width);
		sized(w, width, height);
		w.playback.dismissMessage();
		ASSERT_TRUE(w.tab_to(QStringLiteral("choice: Album"))) << w.focus().toStdString();
		w.press(Qt::Key_Space);
		w.settle(300);
		for (const char* title : {"Best Of The Kitchen Orchestra by The Kitchen Orchestra", "Evening Songs by Some Quartet"}) {
			const QQuickItem* words = text_saying(w.window->contentItem(), QLatin1String(title));
			ASSERT_NE(words, nullptr) << title;
			const QQuickItem* note = text_saying(w.window->contentItem(), QString::fromUtf8(title[0] == 'B' ? "1994  ·  JP  ·  CD  ·  Sunrise Records  ·  8 tracks, as yours; lengths within 6 seconds"
			                                                                                        : "2001  ·  DE  ·  CD  ·  Another Label  ·  8 tracks, as yours; lengths within 7 seconds"));
			ASSERT_NE(note, nullptr) << title;
			for (const QQuickItem* part : {words, note}) {
				ASSERT_GT(part->width(), 0) << title;
				EXPECT_GT(share_in_view(part), 0.99) << title;
				EXPECT_GT(std::min(part->width(), part->implicitWidth()), 200) << title;
			}
			const QRectF a = words->mapRectToScene(QRectF(0, 0, words->width(), words->height())), b = note->mapRectToScene(QRectF(0, 0, note->width(), note->height()));
			EXPECT_FALSE(a.adjusted(1, 1, -1, -1).intersects(b.adjusted(1, 1, -1, -1))) << "one over the other";
		}
		w.press(Qt::Key_Escape);
		w.settle(200);
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A choice's list opens beside its button and never over it: where there was little room below it
// lay over the button, and the second click of a double click chose what was under it then: on the
// CD's page another album's names, kept for the disc.
TEST(Window, AChoicesListLeavesItsButtonFree) {
	Music music("window-choices");
	qputenv("ARIETTA_CD_DRIVES", "");
	for (int i = 0; i < 24; ++i) {
		const std::string letter(1, (char)('A' + i)), folder = "window-choices/music/Album " + letter;
		fs::create_directories(test_files::temp_dir() / folder);
		test_files::write_file(folder + "/01.flac", test_files::flac_tagged({{"ALBUM", "Album " + letter}, {"ALBUMARTIST", "Band " + letter}, {"ARTIST", "Band " + letter}, {"TITLE", "Song"}, {"GENRE", "Genre " + letter}, {"DATE", std::to_string(1950 + 3 * i)}}));
	}
	{
		arietta::Library library(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	int chosen = 0, above = 0, limited = 0;
	// Every choice in view on the page: its list open, then a double click on it.
	const auto look = [&](const char* page) {
		SCOPED_TRACE(page);
		w.playback.dismissMessage();
		w.settle(200);
		std::vector<QQuickItem*> all;
		const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
			if (!item->isVisible()) return;
			if (item->property("menuWidth").isValid() && item->property("narrowed").isValid() && share_in_view(item) > 0.99) all.push_back(item);
			for (QQuickItem* child : item->childItems()) walk(child);
		};
		walk(w.window->contentItem());
		EXPECT_FALSE(all.empty());
		for (QQuickItem* choice : all) {
			SCOPED_TRACE(choice->property("name").toString().toStdString() + " at " + std::to_string(w.window->width()) + " x " + std::to_string(w.window->height()));
			QObject* list = nullptr;
			for (QObject* o : choice->findChildren<QObject*>()) if (o->inherits("QQuickPopup")) list = o;
			ASSERT_NE(list, nullptr);
			const QVariant value = choice->property("value");
			const QRectF button = choice->mapRectToScene(QRectF(0, 0, choice->width(), choice->height()));
			QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, button.center().toPoint());
			ASSERT_TRUE(QTest::qWaitFor([&] { return list->property("opened").toBool(); }, 2000));
			w.settle(150);
			QQuickItem* rows = qvariant_cast<QQuickItem*>(list->property("contentItem"));
			ASSERT_NE(rows, nullptr);
			const QQuickItem* popup = rows->parentItem();
			const QRectF shown = popup->mapRectToScene(QRectF(0, 0, popup->width(), popup->height()));
			EXPECT_FALSE(shown.intersects(button)) << "the list lies over its button";
			EXPECT_TRUE(QRectF(0, 0, w.window->width(), w.window->height()).contains(shown)) << "the list is not whole in the window";
			EXPECT_GE(shown.height(), std::min(200.0, rows->property("contentHeight").toDouble()));
			above += shown.bottom() <= button.top();
			limited += shown.height() < std::min(420.0, rows->property("contentHeight").toDouble() + 8) - 1;
			QMetaObject::invokeMethod(list, "close");
			ASSERT_TRUE(QTest::qWaitFor([&] { return !list->property("visible").toBool(); }, 2000));
			click_twice(w, button.center().toPoint());
			w.settle(300);
			++chosen;
			EXPECT_EQ(choice->property("value"), value) << "chosen by the second click of a double click";
			QMetaObject::invokeMethod(list, "close");
			ASSERT_TRUE(QTest::qWaitFor([&] { return !list->property("visible").toBool(); }, 2000));
		}
	};
	QQuickItem* bar = shown_with(w.window->contentItem(), "expanded");
	ASSERT_NE(bar, nullptr);
	bar->setProperty("expanded", true);
	for (const auto& [width, height] : {std::pair{1280, 800}, {900, 560}}) {
		sized(w, width, height);
		look("the albums");
	}
	for (const int albums : {4, 6}) {
		CdInTheWindow cd(w, "window-choices-disc");
		cd.unknown_among(albums);
		cd.shown();
		for (const auto& [width, height] : {std::pair{1920, 1080}, {1280, 800}, {900, 560}}) {
			sized(w, width, height);
			ASSERT_TRUE(w.tab_to(QStringLiteral("choice: Album"))) << w.focus().toStdString();      // (scrolled to)
			QMetaObject::invokeMethod(w.window, "keysOff");
			look("the CD");
			EXPECT_EQ(cd.discs->title(), QString()) << "another album's names were taken for the disc";
			EXPECT_EQ(cd.discs->editions().size(), albums);
		}
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("albums"))));
		w.settle(200);
	}
	EXPECT_GE(chosen, 14);
	EXPECT_GT(above, 0) << "none had to open above its button: there is nothing to look at here";
	EXPECT_GT(limited, 0);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The log of a rip, a text in a panel of its own at the end of the page: the keys on it bring the
// panel into view. (The page was left where it was: only the text in its panel was looked at.) A
// click into the text does not move the page. And the page is no wider than the window: in a
// narrow one a row of choices held every line of it wider, and their ends were cut off.
TEST(Window, TheLogOfARipIsShownToTheKeys) {
	Music music("window-rip-log");
	const cd_test::Disc image = cd_test::write_disc("window-rip-log-disc", std::vector<cd_test::Track>(6, cd_test::Track{"Short One", "", 330}), "Short Disc", "Test Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	Window w(music, QStringLiteral("rip"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.discs.lookNow();
	ASSERT_TRUE(w.discs.present());
	w.ripper.start({{"folder", QUrl::fromLocalFile(QString::fromStdString((music.dir / "rips").generic_string())).toString()}, {"kind", "flac"}});
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.ripper.state().value("state").toString() == "done"; }, 60000)) << w.ripper.state().value("problem").toString().toStdString();
	for (const auto& [width, height] : {std::pair{1280, 800}, {900, 640}}) {
		SCOPED_TRACE(height);
		sized(w, width, height);
		w.playback.dismissMessage();
		QMetaObject::invokeMethod(w.window, "keysOff");
		QQuickItem* log = shown_item(w.window->contentItem(), [](QQuickItem* i) { return i->inherits("QQuickTextEdit") && i->property("readOnly").toBool(); });
		ASSERT_NE(log, nullptr);
		const auto scrolls = [](QQuickItem* from) {
			do from = from->parentItem();
			while (from && !from->inherits("QQuickFlickable"));
			return from;
		};
		QQuickItem* panel = scrolls(log);
		ASSERT_NE(panel, nullptr);
		QQuickItem* page = scrolls(panel);
		ASSERT_NE(page, nullptr);
		page->setProperty("contentY", 0);
		w.settle(100);
		ASSERT_LT(share_in_view(panel), 0.9);
		log->forceActiveFocus(Qt::TabFocusReason);
		w.settle(100);
		if (panel->height() < page->height()) EXPECT_GT(share_in_view(panel), 0.99);
		else EXPECT_GT(in_view(panel, panel->mapRectToScene(QRectF(0, 0, panel->width(), panel->height()))).height(), page->height() * 0.6);
		// By a click where only a strip of it is in view, the page stays.
		QMetaObject::invokeMethod(w.window, "keysOff");
		const double above = panel->mapToItem(qvariant_cast<QQuickItem*>(page->property("contentItem")), QPointF()).y() - page->height() + 60;
		page->setProperty("contentY", above);
		w.settle(100);
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::NoModifier, panel->mapToScene(QPointF(200, 30)).toPoint());
		w.settle(100);
		EXPECT_EQ(w.window->activeFocusItem(), log);
		EXPECT_NEAR(page->property("contentY").toDouble(), above, 1);
		for (const char* language : {"de", "en"}) {
			w.languages.choose(QLatin1String(language));
			w.settle(200);
			EXPECT_LE(panel->parentItem()->width(), page->width()) << language;
		}
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	w.discs.lookNow();
	fs::remove(image.cue);
	fs::remove(fs::path(image.cue).replace_extension(".bin"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

#ifdef ARIETTA_FAKE_ALSA_PLUGIN
// The page of the report scrolls: at every size the results of the silent check can be read to
// their last line, and the "Stop" of the test that is heard can be pressed while it plays. The
// device is a stand-in (tests/fake_alsa_device.h) that writes into a file; nothing is heard.
TEST(Window, TheReportsPageShowsItsResultsAndItsStop) {
	Music music("window-report-page");
	qputenv("ARIETTA_CD_DRIVES", "");
	const std::string gone = (music.dir / "gone").generic_string(), heard = (music.dir / "heard.raw").generic_string();
	const auto define = [&](const std::string& more) {
		return "pcm.arietta_fake_window { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  record \"" + heard + "\"  " + more + " }\n"
		     + "pcm.arietta_fake_window_in { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  listen \"" + heard + "\" }\n";
	};
	auto devices = std::make_unique<FakeDevices>("window-report", define(""));
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.chooseOutput(QStringLiteral("alsa"), QStringLiteral("arietta_fake_window"));
	w.settle(200);
	ASSERT_TRUE(w.playback.checkable());
	// A device that goes away in the middle of a song, five times: what the page lists as interruptions.
	devices.reset();
	devices = std::make_unique<FakeDevices>("window-report", define("vanish_after 0.4  gone_file \"" + gone + "\""));
	for (int i = 0; i < 5; ++i) {
		fs::remove(gone);
		const int before = w.playback.diagnostics().value("failed").toInt();
		w.playback.playAlbum(w.library.albums()->value(0, "albumId").toLongLong(), 0);
		ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.diagnostics().value("failed").toInt() > before; }, 15000)) << w.playback.message().toStdString();
		w.settle(200);
	}
	fs::remove(gone);
	devices.reset();
	devices = std::make_unique<FakeDevices>("window-report", define(""));
	const auto keys_on = [&](QQuickItem* item) {       // as Tab brings them
		QMetaObject::invokeMethod(w.window, "keysOff");
		item->forceActiveFocus(Qt::TabFocusReason);
		w.settle(100);
	};
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openReport"));
	w.settle(300);
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.reporting(); }, 15000));
	const std::vector<std::pair<int, int>> sizes{{1280, 800}, {1280, 720}, {900, 560}};
	// The pattern, recorded from the stand-in's twin; what stops it is in view as it begins.
	sized(w, 900, 560);
	w.playback.selfTest(QStringLiteral("arietta_fake_window_in"));
	ASSERT_TRUE(w.playback.selfTesting()) << w.playback.check().toStdString();
	w.settle(200);
	ASSERT_NE(button_saying(w.window->contentItem(), QStringLiteral("Stop")), nullptr);
	EXPECT_GT(share_in_view(button_saying(w.window->contentItem(), QStringLiteral("Stop"))), 0.99) << "nothing to stop the pattern with in view";
	for (const char* language : {"en", "de"}) {
		w.languages.choose(QLatin1String(language));
		for (const auto& [width, height] : sizes) {
			SCOPED_TRACE(std::string(language) + ", " + std::to_string(width) + " x " + std::to_string(height));
			sized(w, width, height);
			ASSERT_TRUE(w.playback.selfTesting()) << "the pattern ended before it was looked at";
			QQuickItem* button = button_saying(w.window->contentItem(), QCoreApplication::translate("ReportPage", "Stop"));
			ASSERT_NE(button, nullptr);
			QQuickItem* pressed = shown_item(button, [](QQuickItem* i) { return i->inherits("QQuickMouseArea"); });
			ASSERT_NE(pressed, nullptr);
			keys_on(pressed);
			EXPECT_GT(share_in_view(button), 0.99) << "\"Stop\" of the test that is heard is out of view";
		}
	}
	w.languages.choose(QStringLiteral("en"));
	w.playback.stopCheck();
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.checking(); }, 30000));
	// The silent check, to its end.
	w.playback.checkOutput(false);
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.checking(); }, 60000)) << w.playback.check().toStdString();
	const QString result = w.playback.check();
	ASSERT_TRUE(result.contains(QStringLiteral(" tried: "))) << result.toStdString();
	for (const auto& [width, height] : sizes) {
		SCOPED_TRACE(std::to_string(width) + " x " + std::to_string(height));
		sized(w, width, height);
		QQuickItem* text = shown_item(w.window->contentItem(), [&](QQuickItem* i) { return i->inherits("QQuickTextEdit") && i->property("text").toString() == result; });
		ASSERT_NE(text, nullptr);
		QQuickItem* panel = text;
		while (panel && !panel->inherits("QQuickFlickable")) panel = panel->parentItem();
		ASSERT_NE(panel, nullptr);
		keys_on(text);
		EXPECT_GT(share_in_view(panel), 0.99) << "the results are out of view";
		panel->setProperty("contentY", std::max(0.0, panel->property("contentHeight").toDouble() - panel->height()));
		w.settle(100);
		QRectF last;
		QMetaObject::invokeMethod(text, "positionToRectangle", Q_RETURN_ARG(QRectF, last), Q_ARG(int, (int)result.trimmed().size() - 1));
		const QRectF line = text->mapRectToScene(QRectF(0, last.y(), text->width(), last.height()));
		EXPECT_GE(in_view(text, line).height(), line.height() - 1) << "their last line cannot be read";
	}
	w.playback.stop();
	w.playback.chooseOutput(QStringLiteral("none"), QString());
	w.settle(100);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}
#endif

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
	Music music("window-elsewhere", true);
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

// A button that opens a list closes it again: the press on it closed the list, and the click that
// came of it opened it anew (the outputs beside the volume, "More…", a list of choices).
TEST(Window, AButtonThatOpensAListClosesItAgain) {
	Music music("window-toggle");
	qputenv("ARIETTA_CD_DRIVES", "");
	const auto toggles = [&](Window& w, const QString& name) {
		SCOPED_TRACE(name.toStdString());
		QQuickItem* button = nullptr;
		std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
			if (!item || button || !item->isVisible()) return;
			QAccessibleInterface* a = QAccessible::queryAccessibleInterface(item);
			if (a && a->isValid() && a->text(QAccessible::Name).startsWith(name) && item->width() > 0) button = item;
			for (QQuickItem* child : item->childItems()) look(child);
		};
		look(w.window->contentItem());
		ASSERT_NE(button, nullptr);
		const QPoint at = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
		// Popups that are open: their items hang under the window's overlay.
		const auto open = [&] {
			int n = 0;
			for (QObject* o : w.window->findChildren<QObject*>())
				if (o->inherits("QQuickPopup") && o->property("opened").toBool() && !o->inherits("QQuickToolTip")) ++n;
			return n;
		};
		const int before = open();
		for (int round = 0; round < 2; ++round) {
			QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, at);
			w.settle();
			EXPECT_EQ(open(), before + 1) << "opened, round " << round;
			QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, at);
			w.settle();
			EXPECT_EQ(open(), before) << "closed again, round " << round;
		}
		// A click elsewhere closes it too.
		QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, at);
		w.settle();
		EXPECT_EQ(open(), before + 1);
		QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(w.window->width() / 2, 30));
		w.settle();
		EXPECT_EQ(open(), before);
	};
	{
		Window w(music, QStringLiteral("album:1"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		toggles(w, QStringLiteral("Choose output"));
		toggles(w, QStringLiteral("More"));
	}
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	toggles(w, QStringLiteral("Language"));
}

// What is chosen from a menu closes it, also where choosing it gives the menu another list: "Output settings…" shows a
// page that lists the outputs anew, and the entry was gone before it had closed its menu.
TEST(Window, AMenuClosesAtWhatIsChosenFromIt) {
	Music music("window-menu-closes");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("home"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	auto* list = w.window->findChild<QObject*>(QStringLiteral("outputList"));
	ASSERT_NE(list, nullptr);
	const auto place = [&] { return w.window->property("place").toString(); };
	// By the keys: the last entry, whatever outputs there are above it.
	const auto choose_last = [&] {
		QMetaObject::invokeMethod(list, "open");
		w.settle();
		ASSERT_TRUE(list->property("opened").toBool());
		list->setProperty("currentIndex", list->property("count").toInt() - 1);
		w.press(Qt::Key_Return);
		w.settle(300);
	};
	choose_last();
	EXPECT_EQ(place(), QStringLiteral("settings"));
	EXPECT_FALSE(list->property("visible").toBool());
	// By the pointer.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("home"))));
	QMetaObject::invokeMethod(list, "open");
	w.settle();
	QQuickItem* last = nullptr;
	QMetaObject::invokeMethod(list, "itemAt", Q_RETURN_ARG(QQuickItem*, last), Q_ARG(int, list->property("count").toInt() - 1));
	ASSERT_NE(last, nullptr);
	QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, last->mapToScene(QPointF(last->width() / 2, last->height() / 2)).toPoint());
	w.settle(300);
	EXPECT_EQ(place(), QStringLiteral("settings"));
	EXPECT_FALSE(list->property("visible").toBool());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The players on the network answer seconds after the list of outputs is open. They come on top of it, and it grows
// upwards: nothing that is shown already moves from under the pointer, and the keys stay where they are.
TEST(Window, TheListOfOutputsDoesNotMoveWhenThePlayersAnswer) {
	Music music("window-outputs");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("album:1"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	auto* list = w.window->findChild<QObject*>(QStringLiteral("outputList"));
	ASSERT_NE(list, nullptr);
	auto* rows = w.playback.outputs();
	const auto show = [&](std::initializer_list<QVariantList> more) {
		QVector<QVariantList> all{{"default", "", "The one in use", "", true, false}, {"pipewire", "a", "Speakers", "", false, false}, {"alsa", "b", "USB DAC", "", false, false}};
		all.append(QVector<QVariantList>(more));
		rows->reset(all);
		w.settle();
	};
	const QVariantList first{"network", "http://1", "Living room", "", false, false}, second{"airplay", "2", "Kitchen", "", false, false};
	show({});
	QMetaObject::invokeMethod(list, "open");
	w.settle();
	show({});                                      // (whatever this computer listed meanwhile)
	const auto places = [&] {
		std::map<QString, double> at;
		const int count = list->property("count").toInt();
		for (int i = 0; i < count; ++i) {
			QQuickItem* item = nullptr;
			QMetaObject::invokeMethod(list, "itemAt", qReturnArg(item), i);
			if (item) at[item->property("text").toString()] = item->mapToScene({}).y();
		}
		return at;
	};
	const auto highlighted = [&] {
		QQuickItem* item = nullptr;
		QMetaObject::invokeMethod(list, "itemAt", qReturnArg(item), list->property("currentIndex").toInt());
		return item ? item->property("text").toString() : QString();
	};
	const auto before = places();
	ASSERT_EQ(before.size(), 4u);
	EXPECT_EQ(highlighted(), "The one in use");
	QTest::keyClick(w.window, Qt::Key_Down);
	w.settle();
	EXPECT_EQ(highlighted(), "Speakers  ·  PipeWire");
	show({first});
	const auto one = places();
	show({first, second});
	const auto two = places();
	ASSERT_EQ(two.size(), 6u);
	for (const auto& [text, y] : before) {
		EXPECT_NEAR(one.at(text), y, 0.5) << text.toStdString();
		EXPECT_NEAR(two.at(text), y, 0.5) << text.toStdString();
		EXPECT_LT(two.at("Living room  ·  UPnP"), y) << "above all that is on this computer";
	}
	EXPECT_NEAR(two.at("Living room  ·  UPnP"), one.at("Living room  ·  UPnP"), 0.5);
	EXPECT_EQ(highlighted(), "Speakers  ·  PipeWire") << "the keys are where they were";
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

// ListenBrainz takes the token no longer (made anew on its page), Last.fm the session (Arietta's
// access withdrawn there): the page says to connect again and offers it, beside "Disconnect", which
// throws away what waits. It offered "Disconnect" alone. Connected again, what waited arrives.
TEST(Window, AnAccountNoLongerTakenIsConnectedAgainOnThePage) {
	Music music("window-account-again");
	qputenv("ARIETTA_CD_DRIVES", "");
	QByteArray good = "1";
	QStringList listens, scrobbles;
	FakeCatalogue service;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path == "/1/validate-token") return {200, R"({"code": 200, "valid": true, "user_name": "tester"})"};
		if (a.path == "/1/submit-listens") {
			if (a.auth != "Token tok-" + good) return {401, "{}"};
			for (const QJsonValue& v : QJsonDocument::fromJson(a.body).object().value("payload").toArray())
				listens << v.toObject().value("track_metadata").toObject().value("track_name").toString();
			return {200, "{}"};
		}
		QMap<QString, QString> p;
		for (const auto& [n, v] : QUrlQuery(QString::fromUtf8(a.body)).queryItems(QUrl::FullyDecoded)) p[n] = v;
		if (p["method"] == "auth.getToken") return {200, R"({"token": "tok"})"};
		if (p["method"] == "auth.getSession") return {200, R"({"session": {"name": "tester", "key": "sk-)" + good + R"("}})"};
		if (p["sk"] != "sk-" + good) return {403, R"({"error": 9, "message": "Invalid session key"})"};
		for (int i = 0; p.contains(QStringLiteral("track[%1]").arg(i)); ++i) scrobbles << p[QStringLiteral("track[%1]").arg(i)];
		return {200, R"({"scrobbles": {"@attr": {"accepted": 1, "ignored": 0}}})"};
	};
	const auto heard = [](const std::string& title) {
		arietta::Listened l;
		l.title = title;
		l.artist = "Band";
		l.path = "/music/x.flac";
		l.counted = true;
		l.seconds = l.duration = 200;
		return l;
	};
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.listenbrainz.setAddress(service.address());
	w.lastfm.setAddresses(service.address() + "/2.0/", service.address() + "/allow");
	w.lastfm.setAskEvery(50);
	w.lastfm.setOpenPage([](const QUrl&) { return true; });       // the listener allows it at once
	// What the page shows under that name, if it does.
	const auto shown = [&](const char* property, const QString& is) {
		std::function<QQuickItem*(QQuickItem*)> look = [&](QQuickItem* in) -> QQuickItem* {
			if (!in->isVisible()) return nullptr;
			if (in->property(property).toString() == is) return in;
			for (QQuickItem* c : in->childItems())
				if (QQuickItem* found = look(c)) return found;
			return nullptr;
		};
		return look(w.window->contentItem());
	};
	const auto press = [&](const QString& name) {
		QQuickItem* b = shown("text", name);
		return b && QMetaObject::invokeMethod(b, "clicked");
	};
	const QString hint = QStringLiteral("your user token");

	ASSERT_NE(shown("hint", hint), nullptr);
	shown("hint", hint)->setProperty("text", "tok-1");
	ASSERT_TRUE(press("Connect"));
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.listenbrainz.on() && !w.listenbrainz.busy(); }));
	ASSERT_TRUE(press("Connect to Last.fm"));
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.lastfm.on(); }));
	w.settle();
	EXPECT_EQ(shown("hint", hint), nullptr);                      // connected: nothing to give
	EXPECT_EQ(shown("text", "Connect to Last.fm"), nullptr);

	good = "2";
	for (const char* t : {"One", "Two"}) {
		w.listenbrainz.listened(heard(t));
		w.lastfm.listened(heard(t));
	}
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.listenbrainz.failed() && w.lastfm.failed(); }));
	w.settle();
	EXPECT_NE(shown("text", "Disconnect"), nullptr);
	QQuickItem* field = shown("hint", hint);
	ASSERT_NE(field, nullptr) << "told to connect again with the token, with nowhere to give it";
	EXPECT_EQ(field->property("text").toString(), QString());      // not the one that is good no longer
	ASSERT_NE(shown("text", "Connect to Last.fm"), nullptr) << "told to connect again, with \"Disconnect\" alone to press";
	field->setProperty("text", "tok-2");
	ASSERT_TRUE(press("Connect"));
	ASSERT_TRUE(press("Connect to Last.fm"));
	EXPECT_TRUE(QTest::qWaitFor([&] { return listens.size() == 2 && scrobbles.size() == 2; }));
	EXPECT_EQ(listens.join(", ").toStdString(), "One, Two");
	EXPECT_EQ(scrobbles.join(", ").toStdString(), "One, Two");
	w.settle();
	EXPECT_EQ(shown("hint", hint), nullptr);
	EXPECT_EQ(shown("text", "Connect to Last.fm"), nullptr);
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

namespace {

// Forty-eight more tracks for the album of a test's music.
void forty_eight_more(Music& music) {
	for (int i = 10; i < 58; ++i) music.put("Key Band - Key Album (2020)/" + std::to_string(i) + " - Excerpt " + std::to_string(i) + ".wav", 0.1);
	arietta::Library lib(music.db.toStdString());
	arietta::ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	arietta::scan(lib, options);
}

// The list the keys are in.
QQuickItem* list_of_the_keys(Window& w) {
	QQuickItem* list = w.target()->activeFocusItem();
	while (list && !list->property("chosenCount").isValid()) list = list->parentItem();
	return list;
}

}  // namespace

// What was searched for is found again whenever the library is read again (every two seconds of a
// scan): the lists stay where they are.
TEST(Window, SearchResultsStayWhereTheyAreWhenTheLibraryIsReadAgain) {
	Music music("window-search-scan");
	forty_eight_more(music);
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.press(Qt::Key_F, Qt::ControlModifier);
	for (const char c : std::string("excerpt")) QTest::keyClick(w.target(), c);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 48; }, 3000));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith("row: ") && f.contains("Excerpt"); })) << w.focus().toStdString();
	QPointer<QQuickItem> list = list_of_the_keys(w);
	ASSERT_TRUE(list);
	w.press(Qt::Key_End);
	w.settle(300);
	const double at = list->property("contentY").toDouble();
	ASSERT_GT(at, 0);
	const QString row = w.focus();
	music.put("Key Band - Key Album (2020)/90 - Excerpt 90.wav", 0.1);
	w.library.rescan();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 49; }, 8000));
	w.settle(200);
	EXPECT_NEAR(list->property("contentY").toDouble(), at, 45);
	EXPECT_EQ(w.focus().toStdString(), row.toStdString());
	// Other words: from the top.
	w.press(Qt::Key_F, Qt::ControlModifier);
	w.press(Qt::Key_A, Qt::ControlModifier);
	for (const char c : std::string("excerpt 1")) QTest::keyClick(w.target(), c);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.foundTracks()->count() == 10; }, 3000));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A folder that holds folders and tracks, from the keyboard: down from the last folder to the first
// track and up again, and Tab round the window comes to the tracks.
TEST(Window, AFoldersTracksAreReachedFromItsFolders) {
	Music music("window-folder-both");
	music.put("Mixed/Aa/01 - Inner A.wav", 0.2);
	music.put("Mixed/Bb/01 - Inner B.wav", 0.2);
	music.put("Mixed/01 - Loose One.wav", 0.2);
	music.put("Mixed/02 - Loose Two.wav", 0.2);
	{
		arietta::Library lib(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("folders"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	for (int i = 0; i < 3 && !w.focus().contains(QStringLiteral("Folder Mixed")); ++i) {
		ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Folder ")); })) << w.focus().toStdString();
		for (int down = 0; down < 4 && !w.focus().contains(QStringLiteral("Folder Mixed")); ++down) w.press(Qt::Key_Down);
		if (w.focus().contains(QStringLiteral("Folder Mixed"))) break;
		w.press(Qt::Key_Return);
		w.settle(200);
	}
	ASSERT_EQ(w.focus(), QStringLiteral("row: Folder Mixed"));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.focus() == QStringLiteral("row: Folder Aa"); })) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_EQ(w.focus(), QStringLiteral("row: Folder Bb"));
	w.press(Qt::Key_Down);
	EXPECT_TRUE(w.focus().contains(QStringLiteral("Loose One"))) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_TRUE(w.focus().contains(QStringLiteral("Loose Two"))) << w.focus().toStdString();
	w.press(Qt::Key_Up);
	w.press(Qt::Key_Up);
	EXPECT_EQ(w.focus(), QStringLiteral("row: Folder Bb"));
	// On with Tab, and round: the tracks are a stop too.
	bool tracks = false;
	QStringList stops;
	for (int i = 0; i < 80 && !tracks; ++i) {
		w.press(Qt::Key_Tab);
		w.settle(5);
		tracks = w.focus().contains(QStringLiteral("Loose"));
		stops << w.focus();
	}
	EXPECT_TRUE(tracks) << "Tab went:\n  " << joined(stops).toStdString();
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The table's headings and the bar for the rows chosen lie over the rows: the row the keys are on is
// never under them.
TEST(Window, TheRowTheKeysAreOnIsNeverUnderTheHeadingsOrTheBar) {
	Music music("window-under-bars");
	forty_eight_more(music);
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: ")); })) << w.focus().toStdString();
	QQuickItem* list = list_of_the_keys(w);
	ASSERT_NE(list, nullptr);
	const auto row = [&] {
		const QQuickItem* now = qvariant_cast<QQuickItem*>(list->property("currentItem"));
		return now ? now->mapRectToItem(list, now->boundingRect()) : QRectF();
	};
	const auto high = [&](const char* bar) {
		const QQuickItem* i = qvariant_cast<QQuickItem*>(list->property(bar));
		return i && i->isVisible() ? i->height() : 0.0;
	};
	w.press(Qt::Key_End);
	w.settle(100);
	for (int i = 0; i < 25; ++i) {
		w.press(Qt::Key_Up);
		w.settle(5);
		ASSERT_GE(row().top(), high("headerItem") - 0.5) << i;
	}
	w.press(Qt::Key_Home);
	w.settle(100);
	for (int i = 0; i < 25; ++i) {
		w.press(Qt::Key_Down, Qt::ShiftModifier);
		w.settle(5);
		ASSERT_LE(row().bottom(), list->height() - high("footerItem") + 0.5) << i;
	}
	EXPECT_GT(high("footerItem"), 0);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// With Ctrl or Shift held a click chooses the row, also where it falls on a name that leads elsewhere.
TEST(Window, AClickWithCtrlOnANameChoosesTheRow) {
	Music music("window-ctrl-name");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("tracks"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: ")); })) << w.focus().toStdString();
	QQuickItem* list = list_of_the_keys(w);
	ASSERT_NE(list, nullptr);
	ASSERT_EQ(list->property("chosenCount").toInt(), 0);
	const QString page = w.heading();
	int chosen = 0;
	for (const auto& [row, words] : {std::pair{0, "Key Band"}, std::pair{1, "Key Album"}, std::pair{2, "2021"}}) {
		QQuickItem* there = nullptr;
		for (int i = 0; i < 3 && !there; ++i) {
			QQuickItem* line = row_of(list, i);
			if (!line || list->property("model").value<QObject*>() == nullptr) continue;
			QQuickItem* name = text_saying(line, QString::fromLatin1(words));
			if (name && !line->property("picked").toBool()) there = name;
		}
		ASSERT_NE(there, nullptr) << words;
		QTest::mouseClick(w.target(), Qt::LeftButton, Qt::ControlModifier, there->mapToScene(QPointF(words == std::string("2021") ? there->width() - 6 : 6, there->height() / 2)).toPoint());
		w.settle(50);
		EXPECT_EQ(w.heading(), page) << words;
		EXPECT_EQ(list->property("chosenCount").toInt(), ++chosen) << words;
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// An album's page keeps its place and what was chosen on it while another album is opened over it.
TEST(Window, AnAlbumsPageKeepsItsPlaceUnderAnother) {
	Music music("window-album-place");
	forty_eight_more(music);
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album_called(w.library, QStringLiteral("Key Album")))));
	w.settle(200);
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: 1. First")); })) << w.focus().toStdString();
	QPointer<QQuickItem> list = list_of_the_keys(w);
	ASSERT_TRUE(list);
	w.press(Qt::Key_End);
	for (int i = 0; i < 4; ++i) w.press(Qt::Key_Up, Qt::ShiftModifier);
	w.settle(200);
	ASSERT_EQ(list->property("chosenCount").toInt(), 5);
	const double at = list->property("contentY").toDouble();
	const int index = list->property("currentIndex").toInt();
	ASSERT_GT(at, 0);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album_called(w.library, QStringLiteral("Other Album")))));
	w.settle(200);
	ASSERT_EQ(w.library.albumTracks()->count(), 1);
	w.press(Qt::Key_Left, Qt::AltModifier);
	w.settle(300);
	ASSERT_TRUE(list);
	EXPECT_EQ(list->property("count").toInt(), 50);
	EXPECT_EQ(list->property("chosenCount").toInt(), 5);
	EXPECT_EQ(list->property("currentIndex").toInt(), index);
	EXPECT_NEAR(list->property("contentY").toDouble(), at, 1);
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// The queue: back from a page opened from it the keys are on the same row, and what its menu does is
// done to the entry it was opened for, though the queue changed meanwhile.
TEST(Window, TheQueueKeepsTheKeysAndItsMenuItsEntry) {
	Music music("window-queue-keys");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("queue"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.queueAlbum(album_called(w.library, QStringLiteral("Key Album")), false);
	w.playback.queueAlbum(album_called(w.library, QStringLiteral("Other Album")), false);
	auto* queue = w.playback.queue();
	ASSERT_TRUE(QTest::qWaitFor([&] { return queue->count() == 3; }, 3000));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: First")); })) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	const QString row = w.focus();
	ASSERT_TRUE(row.startsWith(QStringLiteral("row: Second"))) << row.toStdString();
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openAlbum", Q_ARG(QVariant, album_called(w.library, QStringLiteral("Other Album")))));
	w.settle(200);
	w.press(Qt::Key_Left, Qt::AltModifier);
	w.settle(200);
	EXPECT_EQ(w.focus().toStdString(), row.toStdString());
	w.press(Qt::Key_Menu);
	for (int i = 0; i < 8 && w.focus() != QStringLiteral("menu item: Take out of the queue"); ++i) w.press(Qt::Key_Down);
	ASSERT_EQ(w.focus(), QStringLiteral("menu item: Take out of the queue"));
	w.playback.removeEntry(queue->value(0, "entryId").toULongLong());        // from a phone, say
	ASSERT_TRUE(QTest::qWaitFor([&] { return queue->count() == 2; }, 3000));
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return queue->count() == 1; }, 3000));
	EXPECT_EQ(queue->value(0, "title").toString(), QStringLiteral("Only"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Quitting while files are written asks about those, and then about changes on the page.
TEST(Window, QuittingAsksAboutThePagesChangesAfterTheWork) {
	Music music("window-quit-both");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("rule:unplayed"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.settle(200);
	int quits = 0;
	QObject::connect(&w.engine, &QQmlEngine::quit, &w.engine, [&] { ++quits; });
	QObject* quit = w.window->findChild<QObject*>(QStringLiteral("quitQuestion"));
	QObject* unkept = w.window->findChild<QObject*>(QStringLiteral("unkeptQuestion"));
	ASSERT_NE(quit, nullptr);
	ASSERT_NE(unkept, nullptr);
	ASSERT_TRUE(QMetaObject::invokeMethod(quit, "ask", Q_ARG(QVariant, QStringLiteral("Files are being written."))));
	w.settle(200);
	QQuickItem* button = button_saying(qvariant_cast<QQuickItem*>(quit->property("contentItem")), QStringLiteral("Quit"));
	ASSERT_NE(button, nullptr);
	QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, middle_of(button));
	w.settle(200);
	EXPECT_TRUE(unkept->property("opened").toBool());
	EXPECT_EQ(quits, 0);
	ASSERT_TRUE(QMetaObject::invokeMethod(unkept, "answer", Q_ARG(QVariant, false)));
	w.settle(100);
	EXPECT_EQ(quits, 1);
}

// The numbers of an equaliser's filters: thousands as they are written, nothing taken that is no
// number, and a filter is not changed by going through its fields.
TEST(Window, AnEqualisersFieldsTakeWhatIsMeant) {
	Music music("window-eq-numbers");
	qputenv("ARIETTA_CD_DRIVES", "");
	const fs::path profile = music.dir / "Room ParametricEQ.txt";
	{
		std::FILE* f = std::fopen(profile.generic_string().c_str(), "wb");
		const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 105.4 Hz Gain -3.25 dB Q 0.7071\nFilter 2: ON HSC Fc 8000 Hz Gain 2.0 dB Q 0.70\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	}
	Window w(music, QStringLiteral("albums"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(w.playback.importEq(QUrl::fromLocalFile(QString::fromStdString(profile.generic_string()))));
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openEq"));
	w.settle(300);
	RowModel* bands = w.playback.eqBands();
	ASSERT_TRUE(w.tab_to(QStringLiteral("field: Filter 1, frequency in Hz"))) << w.focus().toStdString();
	// Gone through with Tab: every control of the rows has a name of its own, and nothing is changed.
	QStringList stops;
	for (int i = 0; i < 10; ++i) {
		stops << w.focus();
		w.press(Qt::Key_Tab);
	}
	EXPECT_EQ(QSet<QString>(stops.begin(), stops.end()).size(), stops.size()) << joined(stops).toStdString();
	EXPECT_TRUE(stops.contains(QStringLiteral("button: Take out filter 1"))) << joined(stops).toStdString();
	EXPECT_DOUBLE_EQ(bands->value(0, "hz").toDouble(), 105.4);
	EXPECT_DOUBLE_EQ(bands->value(0, "gain").toDouble(), -3.25);
	EXPECT_DOUBLE_EQ(bands->value(0, "q").toDouble(), 0.7071);
	EXPECT_FALSE(w.playback.eqUnkept());
	const auto type = [&](const char* text) {
		EXPECT_TRUE(w.tab_to(QStringLiteral("field: Filter 1, frequency in Hz"))) << w.focus().toStdString();
		w.press(Qt::Key_A, Qt::ControlModifier);
		for (const char* c = text; *c; ++c) QTest::keyClick(w.target(), *c);
		w.press(Qt::Key_Return);
		return bands->value(0, "hz").toDouble();
	};
	EXPECT_DOUBLE_EQ(type("10k"), 10000);
	EXPECT_DOUBLE_EQ(type("12,000"), 12000);
	EXPECT_DOUBLE_EQ(type("1.5 kHz"), 1500);
	EXPECT_DOUBLE_EQ(type("62.5"), 62.5);
	EXPECT_DOUBLE_EQ(type("250 Hz"), 250);
	EXPECT_DOUBLE_EQ(type("1-2"), 250);
	EXPECT_DOUBLE_EQ(type(""), 250);
	// The kinds are in the window's language.
	EXPECT_NE(button_saying(w.window->contentItem(), QStringLiteral("high shelf")), nullptr);
	w.languages.choose(QStringLiteral("de"));
	w.settle(200);
	EXPECT_EQ(button_saying(w.window->contentItem(), QStringLiteral("high shelf")), nullptr);
	EXPECT_EQ(button_saying(w.window->contentItem(), QStringLiteral("bell")), nullptr);
	w.languages.choose(QStringLiteral("en"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// What came of a rip, or of writing files, is shown for that disc or album and for no other; and that
// no database knows a track is said only where one was asked.
TEST(Window, ResultsBelongToWhatTheyAreOf) {
	Music music("window-results");
	const cd_test::Disc one = cd_test::write_disc("window-results-one", {{"Song One", "", 300}, {"Song Two", "", 300}}, "First Disc", "Band");
	const cd_test::Disc two = cd_test::write_disc("window-results-two", {{"Song Three", "", 450}}, "Second Disc", "Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(one.cue.c_str()));
	Window w(music, QStringLiteral("rip"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.discs.lookNow();
	ASSERT_TRUE(w.discs.present());
	const auto shows = [&](const char* part) {
		w.settle(100);
		return shown_words(w.window->contentItem()).join(QStringLiteral(" | ")).contains(QString::fromLatin1(part));
	};
	w.ripper.start({{"folder", QUrl::fromLocalFile(QString::fromStdString((music.dir / "rips").generic_string())).toString()}, {"kind", "flac"}});
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.ripper.state().value("state").toString() != "working"; }, 40000));
	ASSERT_EQ(w.ripper.state().value("state").toString(), "done") << w.ripper.state().value("problem").toString().toStdString();
	EXPECT_TRUE(shows("Read twice, alike; no database was asked"));
	EXPECT_FALSE(shows("no database knows it"));
	qputenv("ARIETTA_CD_DRIVES", QByteArray(two.cue.c_str()));
	w.discs.lookNow();
	ASSERT_EQ(w.discs.title(), QStringLiteral("Second Disc"));
	EXPECT_TRUE(shows("Second Disc"));
	EXPECT_FALSE(shows("Read twice, alike"));
	qputenv("ARIETTA_CD_DRIVES", "");
	w.discs.lookNow();

	const QVariantMap first{{"albumId", album_called(w.library, QStringLiteral("Key Album"))}}, other{{"albumId", album_called(w.library, QStringLiteral("Other Album"))}};
	w.library.convert(first, {{"kind", "flac"}, {"folder", QString::fromStdString((music.dir / "copies").generic_string())}});
	w.library.waitForConvert();
	ASSERT_EQ(w.library.converting().value("state").toString(), "done");
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openConvert", Q_ARG(QVariant, first)));
	EXPECT_TRUE(shows("2 files made."));
	w.press(Qt::Key_Left, Qt::AltModifier);
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "openConvert", Q_ARG(QVariant, other)));
	EXPECT_FALSE(shows("files made."));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// A server's pages from the keyboard: the keys go along from list to list, and back to the row left.
TEST(Window, AServersListsHandTheKeysOn) {
	Music music("window-server-keys");
	qputenv("ARIETTA_CD_DRIVES", "");
	FakeCatalogue server;
	keep_a_server(server, music);
	Window w(music, QStringLiteral("server"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.servers.albums()->count() == 1; }, 5000));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Server Album")); })) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.servers.tracks()->count() == 2; }, 5000));
	w.settle(200);
	EXPECT_TRUE(w.focus().contains(QStringLiteral("Server Song"))) << w.focus().toStdString();
	w.press(Qt::Key_Down);
	EXPECT_TRUE(w.focus().contains(QStringLiteral("Server Second"))) << w.focus().toStdString();
	w.servers.goBack();
	w.settle(200);
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Server Album"))) << w.focus().toStdString();
}

// On the pictures' page the arrows are the next picture's, but not while the volume has the keys.
TEST(Window, TheVolumeKeepsItsArrowsOnThePicturesPage) {
	Music music("window-visuals-volume");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window(music, QStringLiteral("albums")).playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));
	Window w(music, QStringLiteral("visuals"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QQuickItem* page = shown_with(w.window->contentItem(), "names");
	ASSERT_NE(page, nullptr);
	const int picture = page->property("mode").toInt();
	ASSERT_TRUE(w.tab_to(QStringLiteral("slider: Volume"))) << w.focus().toStdString();
	w.press(Qt::Key_Left);
	w.settle(100);
	EXPECT_LT(w.playback.volumeDb(), 0);
	EXPECT_EQ(page->property("mode").toInt(), picture);
	w.press(Qt::Key_Escape);
	w.press(Qt::Key_Right);
	w.settle(100);
	EXPECT_NE(page->property("mode").toInt(), picture);
}

// The code for the phone is dark on light in both looks: common readers find no other.
TEST(Window, TheCodeForThePhoneIsDarkOnLight) {
	Music music("window-code");
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const char* look : {"dark", "light"}) {
		Window w(music, QStringLiteral("settings:general"));
		ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
		w.playback.setSetting(QStringLiteral("theme"), QString::fromLatin1(look));
		// (A door of the test's own, open to this computer alone.)
		Remote remote(&w.playback, &w.library, QDir::tempPath() + QStringLiteral("/arietta-window-code"), 0, true);
		w.engine.rootContext()->setContextProperty(QStringLiteral("remote"), &remote);
		remote.setOn(true);
		ASSERT_FALSE(remote.qr().isEmpty());
		w.settle(300);
		QQuickItem* code = nullptr;
		const std::function<void(QQuickItem*)> find = [&](QQuickItem* i) {
			if (i->property("modules").isValid() && i->property("cell").isValid()) code = i;
			for (QQuickItem* c : i->childItems()) find(c);
		};
		find(w.window->contentItem());
		ASSERT_NE(code, nullptr);
		const auto grab = code->grabToImage();
		ASSERT_TRUE(grab);
		QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
		if (ready.wait(3000)) {
			const QImage image = grab->image();
			EXPECT_GT(qGray(image.pixel(2, 2)), 200) << look;
			// The corner of its first mark: the fifth module each way, behind four light ones.
			const double cell = code->property("cell").toDouble() * image.width() / code->width();
			EXPECT_LT(qGray(image.pixel((int)(4.5 * cell), (int)(4.5 * cell))), 60) << look;
		} else ADD_FAILURE() << "not drawn: " << look;
		w.engine.rootContext()->setContextProperty(QStringLiteral("remote"), &w.remote);
	}
}

// A menu opened on a track plays that track, also where a filter comes to bear meanwhile (it played the one that had taken its
// place), and what was typed for one folder does not follow into the next.
TEST(Window, AFoldersFilterMovesNothingUnderItsMenuAndStaysInItsFolder) {
	Music music("window-folder-filter");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("folders"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QQuickItem* field = nullptr;
	std::function<void(QQuickItem*)> look = [&](QQuickItem* item) {
		if (item->isVisible() && item->property("hint").toString() == QStringLiteral("Filter this folder")) field = item;
		for (QQuickItem* child : item->childItems()) look(child);
	};
	const auto into = [&](const QString& name) {
		for (int i = 0; i < 4 && !w.library.folder().value("path").toString().endsWith(name); ++i) {
			if (!w.tab_to([](const QString& f) { return f.startsWith(QStringLiteral("row: Folder ")); })) return false;
			if (w.focus().contains(QStringLiteral("Folder Other"))) w.press(Qt::Key_Up);
			w.press(Qt::Key_Return);
			w.settle(200);
		}
		return w.library.folder().value("path").toString().endsWith(name);
	};
	ASSERT_TRUE(into(QStringLiteral("Key Album (2020)"))) << w.focus().toStdString();
	look(w.window->contentItem());
	ASSERT_NE(field, nullptr);
	field->setProperty("text", QStringLiteral("Second"));
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folderTracks()->count() == 1; }, 3000));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.contains(QStringLiteral("Second")) && f.startsWith(QStringLiteral("row: ")); })) << w.focus().toStdString();
	field->setProperty("text", QString());
	QTest::keyClick(w.window, Qt::Key_F10, Qt::ShiftModifier);
	ASSERT_EQ(w.library.folderTracks()->count(), 1) << "before the filter has come to bear";
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.library.folderTracks()->count() == 2; }, 3000));
	w.settle();
	w.press(Qt::Key_Return);
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.playing(); }, 3000));
	EXPECT_EQ(w.playback.title(), QStringLiteral("Second"));
	// The next folder begins without.
	const QString key = w.library.folder().value("key").toString();
	field->setProperty("text", QStringLiteral("Key"));
	w.library.openFolder(key.section(QLatin1Char('/'), 0, 0).section(QLatin1Char('|'), 0, 0) + QStringLiteral("|Other Band - Other Album (2021)"));
	w.settle(500);
	EXPECT_EQ(w.library.folderTracks()->count(), 1);
	EXPECT_TRUE(field->property("text").toString().isEmpty());
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// Two devices of one name are two entries: the keys stay on the one they were on when a player answers.
TEST(Window, TheListOfOutputsTellsTwoOfOneNameApart) {
	Music music("window-outputs-twice");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("album:1"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	auto* list = w.window->findChild<QObject*>(QStringLiteral("outputList"));
	ASSERT_NE(list, nullptr);
	QVector<QVariantList> all{{"default", "", "The one in use", "", true, false, false}, {"alsa", "a", "USB DAC", "", false, false, false}, {"alsa", "b", "USB DAC", "", false, false, false}};
	const auto show = [&] { w.playback.outputs()->reset(all), w.settle(); };
	show();
	QMetaObject::invokeMethod(list, "open");
	w.settle();
	show();
	QTest::keyClick(w.window, Qt::Key_Down);
	QTest::keyClick(w.window, Qt::Key_Down);
	w.settle();
	const auto on = [&] {
		QQuickItem* item = nullptr;
		QMetaObject::invokeMethod(list, "itemAt", qReturnArg(item), list->property("currentIndex").toInt());
		return item ? item->property("modelData").toMap().value(QStringLiteral("key")).toString() : QString();
	};
	ASSERT_EQ(on(), QStringLiteral("alsa|b"));
	all.push_back({"cast", "c", "Kitchen", "", false, false, false});
	show();
	EXPECT_EQ(on(), QStringLiteral("alsa|b"));
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

namespace {
QRectF on_screen(QQuickItem* item) { return item->mapRectToScene(QRectF(0, 0, item->width(), item->height())); }
QQuickItem* named_in(QQuickItem* item, const QString& name) {
	if (item->objectName() == name && item->isVisible()) return item;
	for (QQuickItem* child : item->childItems())
		if (QQuickItem* found = named_in(child, name)) return found;
	return nullptr;
}
}  // namespace

// In a small window, by the keyboard: the straight way is reached with what it says (that it will be louder), a long list of outputs
// follows the keys, and the words of a song can be read to their end with the buttons under them.
TEST(Window, WhatTheKeysComeToIsInView) {
	Music music("window-keys-in-view");
	{
		std::ofstream words(music.dir / "music/Key Band - Key Album (2020)/01 - First.lrc");
		for (int i = 0; i < 80; ++i) words << "[00:" << (i < 10 ? "0" : "") << i % 60 << ".00]Line " << i << "\n";
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("now"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.window->resize(900, 560);
	arietta::DeviceCaps dac;
	dac.id = "dac", dac.name = "HD USB Audio Interface", dac.max_bits = 32;
	for (const uint32_t rate : {8000, 44100, 48000, 96000}) dac.rates.push_back(rate);
	w.playback.setDirectWay([dac](const std::string&) { return dac; }, 0.5);
	w.playback.playAlbum(1);
	w.settle(100);
	w.playback.togglePause();
	ASSERT_TRUE(QTest::qWaitFor([&] { return !w.playback.straight().isEmpty(); }));
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.endsWith(QStringLiteral(": Play straight to it")); })) << w.focus().toStdString();
	QQuickItem* on = w.window->activeFocusItem();
	const QString said = QAccessible::queryAccessibleInterface(on)->text(QAccessible::Description);
	EXPECT_TRUE(said.contains(QStringLiteral("It will be louder"))) << said.toStdString();
	QQuickItem* both = on->parentItem()->parentItem();
	QQuickItem* flick = both;
	while (flick && !flick->inherits("QQuickFlickable")) flick = flick->parentItem();
	ASSERT_NE(flick, nullptr);
	EXPECT_GE(on_screen(both).top(), on_screen(flick).top() - 1);
	EXPECT_LE(on_screen(both).bottom(), on_screen(flick).bottom() + 1);

	// The words.
	ASSERT_TRUE(QTest::qWaitFor([&] { return w.playback.lyricsTimed(); }, 5000));
	QQuickItem* list = nullptr;
	ASSERT_TRUE(w.tab_to([](const QString& f) { return f.endsWith(QStringLiteral(": Lyrics")); }, true)) << w.focus().toStdString();
	w.press(Qt::Key_Return);
	w.settle(300);
	list = named_in(w.window->contentItem(), QStringLiteral("words"));
	ASSERT_NE(list, nullptr);
	for (int i = 0; i < 40 && !list->hasActiveFocus(); ++i) w.press(Qt::Key_Tab);
	ASSERT_TRUE(list->hasActiveFocus());
	EXPECT_TRUE(w.focus().startsWith(QStringLiteral("row: Line "))) << w.focus().toStdString();
	const double at = list->property("contentY").toDouble();
	w.press(Qt::Key_PageDown);
	EXPECT_GT(list->property("contentY").toDouble(), at + 100);
	w.press(Qt::Key_Home);
	EXPECT_LT(list->property("contentY").toDouble(), at + 10);
	for (const char* name : {"sooner", "later"}) {
		ASSERT_TRUE(w.tab_to(QStringLiteral("button: The lines a quarter of a second %1").arg(QLatin1String(name)))) << w.focus().toStdString();
		w.settle(200);
		EXPECT_GE(on_screen(w.window->activeFocusItem()).top(), on_screen(list).top()) << name;
		EXPECT_LE(on_screen(w.window->activeFocusItem()).bottom(), on_screen(list).bottom()) << name;
	}

	// The outputs.
	ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "showSettings", Q_ARG(QVariant, QStringLiteral("output"))));
	(void)QTest::qWaitFor([&] { return !w.playback.listingOutputs(); }, 10000);
	QVector<QVariantList> rows;
	for (int i = 1; i <= 25; ++i) rows.push_back({"alsa", QString::number(i), QStringLiteral("Output %1").arg(i), "PCM to 96 kHz", i == 1, false, false});
	w.playback.outputs()->reset(rows);
	w.settle(300);
	for (const int i : {8, 25}) {
		ASSERT_TRUE(w.tab_to([&](const QString& f) { return f.endsWith(QStringLiteral(": Output %1").arg(i)); })) << w.focus().toStdString();
		w.settle(100);
		const QRectF row = on_screen(w.window->activeFocusItem());
		EXPECT_GE(row.top(), 60) << i;
		EXPECT_LE(row.bottom(), 560 - 90) << i;
	}
	EXPECT_TRUE(w.complaints.isEmpty()) << joined(w.complaints).toStdString();
}

// What is only there for another kind of output is not offered by the search (it led to a page without it).
TEST(Window, SettingsSearchOffersOnlyWhatIsThere) {
	Music music("window-settings-offered");
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QStringLiteral("settings:general"));
	ASSERT_NE(w.window, nullptr);
	const auto found = [&](const QString& word) {
		if (!w.tab_to(QStringLiteral("field: Search settings"))) return -1;
		w.target()->activeFocusItem()->setProperty("text", word);
		w.settle(100);
		QQuickItem* page = w.target()->activeFocusItem();
		while (page && !page->property("hits").isValid()) page = page->parentItem();
		return page ? (int)page->property("hits").toList().size() : -1;
	};
	EXPECT_EQ(found(QStringLiteral("all in one stream")), 0);
	EXPECT_EQ(found(QStringLiteral("delay on the receiver")), 0);
	EXPECT_GT(found(QStringLiteral("crossfeed")), 0);
	w.playback.chooseOutput(QStringLiteral("network"), QStringLiteral("http://127.0.0.1:9/player.xml"));
	w.settle(200);
	EXPECT_GT(found(QStringLiteral("all in one stream")), 0);
}

// A screen reader gets the readings of Levels.
TEST(Window, TheLevelsAreSaidToo) {
	Music music("window-levels-said", true);
	qputenv("ARIETTA_CD_DRIVES", "");
	{
		Window before(music, QString());
		before.playback.setSetting(QStringLiteral("visual"), 4);
		before.playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));
	}
	Window w(music, QStringLiteral("visuals"));
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	w.playback.playAlbum(1);
	const auto said = [&] {
		QQuickItem* item = named_in(w.window->contentItem(), QStringLiteral("levelsSaid"));
		QAccessibleInterface* a = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
		return a ? a->text(QAccessible::Name) : QString();
	};
	static const QRegularExpression reading(QStringLiteral("^Peak, left: .?[0-9]+\\.[0-9] dB; Peak, right: .?[0-9]+\\.[0-9] dB; Loudness, the last 3 seconds: .?[0-9]+\\.[0-9] LUFS$"));
	EXPECT_TRUE(QTest::qWaitFor([&] { return said().contains(reading); }, 4000)) << said().toStdString();
}

// Calm, the album's picture does not go on and off with songs of an eighth of a second; Lively, it is the one that plays.
TEST(Window, ACalmAlbumChangesOnceASecondAtMost) {
	Music music("window-album-calm");
	for (const auto& [folder, colour] : {std::pair{"White", Qt::white}, {"Black", Qt::black}}) {
		music.put(std::string(folder) + "/01 - Short.wav", 0.125);
		QImage cover(300, 300, QImage::Format_RGB32);
		cover.fill(colour);
		ASSERT_TRUE(cover.save(QString::fromStdString((music.dir / "music" / folder / "cover.png").generic_string())));
	}
	{
		arietta::Library lib(music.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	Window w(music, QString(), false, false, true);
	ASSERT_NE(w.window, nullptr) << joined(w.complaints).toStdString();
	QVariantList two;
	{
		arietta::Library lib(music.db.toStdString());
		for (const arietta::AlbumRow& a : lib.albums())
			for (const arietta::TrackRow& t : lib.album_tracks(a.id))
				if (t.path.find("/White/") != std::string::npos || t.path.find("/Black/") != std::string::npos || t.path.starts_with("White/") || t.path.starts_with("Black/")) two.push_back((qint64)t.id);
	}
	ASSERT_EQ(two.size(), 2);
	QVariantList many;
	for (int i = 0; i < 60; ++i) many.append(two);
	w.playback.setSetting(QStringLiteral("visual"), 6);
	for (const bool lively : {false, true}) {
		SCOPED_TRACE(lively);
		w.playback.setSetting(QStringLiteral("flicker"), QStringLiteral("calm"));
		ASSERT_TRUE(QMetaObject::invokeMethod(w.window, "show", Q_ARG(QVariant, QStringLiteral("visuals"))));
		w.settle(300);
		w.playback.property("sound").value<QObject*>()->setProperty("pace", lively ? QStringLiteral("fast") : QStringLiteral("calm"));
		w.playback.playTracks(many, 0);
		QQuickItem* sleeve = nullptr;
		ASSERT_TRUE(QTest::qWaitFor([&] { return (sleeve = named_in(w.window->contentItem(), QStringLiteral("sleeve"))) && sleeve->property("there").toBool(); }, 4000));
		QString last = sleeve->property("cover").toString();
		int changes = 0;
		QElapsedTimer time;
		time.start();
		while (time.elapsed() < 3500) {
			w.settle(10);
			const QString now = sleeve->property("there").toBool() ? sleeve->property("cover").toString() : QString();
			changes += now != last;
			last = now;
		}
		if (lively) {
			EXPECT_GT(changes, 8);
		} else {
			EXPECT_LE(changes, 4);
			EXPECT_GE(changes, 1);
		}
		w.playback.stop();
	}
}
