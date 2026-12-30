// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What other players know, read from their records and taken into the library. The records are
// written here as each player writes them (the tables and columns of their own code), with
// made-up music.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "library/db.h"
#include "library/library.h"
#include "library/player_import.h"
#include "portable.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

FileRecord song(const std::string& title, const std::string& artist, const std::string& album, int track) {
	FileRecord f;
	f.size = 1000 + track;
	f.mtime = 5000;
	TrackRecord t;
	t.tags.title = title;
	t.tags.artists = {artist};
	t.tags.album_artists = {artist};
	t.tags.album = album;
	t.tags.track = track;
	t.audio.seconds = 200;
	t.audio.format = "FLAC";
	t.audio.rate = 44100;
	t.audio.bits = 16;
	t.audio.channels = 2;
	t.audio.lossless = true;
	f.tracks.push_back(t);
	return f;
}

fs::path fresh_dir(const std::string& name) {
	const fs::path dir = test_files::temp_dir() / ("imports-" + name);
	fs::remove_all(dir);
	fs::create_directories(dir);
	return dir;
}

void write_text(const fs::path& path, const std::string& text) {
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << text;
}

// A library of five songs in "/music", two albums with a song of the same name, and a disc image.
struct Shelf {
	Library lib{":memory:"};
	int64_t root = 0;
	Shelf() {
		lib.set_clock([] { return (int64_t)1700000000; });
		root = lib.add_root("/music");
		lib.begin();
		lib.store(root, "Ann/First/01 One.flac", song("One", "Ann", "First", 1));
		lib.store(root, "Ann/First/02 Two.flac", song("Two", "Ann", "First", 2));
		lib.store(root, "Bob/Best/01 Intro.flac", song("Intro", "Bob", "Best", 1));
		lib.store(root, "Cid/Best/01 Intro.flac", song("Intro", "Cid", "Best", 1));
		FileRecord image = song("Side A", "Dee", "Disc", 1);
		image.tracks[0].subtrack = 0;
		TrackRecord second = image.tracks[0];
		second.subtrack = 1;
		second.tags.title = "Side B";
		second.tags.track = 2;
		image.tracks.push_back(second);
		lib.store(root, "Dee/Disc.iso", image);
		lib.finish_changes();
		lib.commit();
	}
	int64_t track(const std::string& title, const std::string& artist = "") {
		for (const TrackRow& t : lib.tracks_where(TrackQuery{}))
			if (t.title == title && (artist.empty() || t.artist == artist)) return t.id;
		return 0;
	}
	TrackRow row(const std::string& title, const std::string& artist = "") {
		TrackRow r;
		lib.track(track(title, artist), r);
		return r;
	}
	Names playlist(const std::string& name) {
		Names titles;
		for (const PlaylistEntry& e : lib.playlist_entries(lib.find_playlist(name))) titles.push_back(e.track.title);
		return titles;
	}
};

ImportedTrack imported(const std::string& path, int rating, int plays, int64_t last = 0, const std::string& title = "") {
	ImportedTrack t;
	t.path = path;
	t.rating = rating;
	t.plays = plays;
	t.last_played = last;
	t.title = title;
	return t;
}

}  // namespace

TEST(PlayerImport, AddressesBecomePaths) {
	EXPECT_EQ(path_of_url("file:///home/a%20b/%C3%A9t%C3%A9.flac"), "/home/a b/été.flac");
	EXPECT_EQ(path_of_url("file://localhost/C:/Users/x/Music/One.mp3"), "C:/Users/x/Music/One.mp3");
	EXPECT_EQ(path_of_url("file:///C:/Music/One.mp3"), "C:/Music/One.mp3");
	EXPECT_EQ(path_of_url("FILE:///music/x.flac"), "/music/x.flac");
	EXPECT_EQ(path_of_url("C:\\Music\\Ann\\One.flac"), "C:/Music/Ann/One.flac");
	EXPECT_EQ(path_of_url("/music/50%.flac"), "/music/50%.flac");     // a path is no address: nothing decoded
	EXPECT_EQ(path_of_url("Ann/First/01 One.flac"), "Ann/First/01 One.flac");
	EXPECT_EQ(path_of_url("smb://server/share/One.flac"), "smb://server/share/One.flac");
	EXPECT_EQ(path_of_url("http://radio.example/live"), "");
	EXPECT_EQ(path_of_url("cdda:///dev/sr0/1"), "");
	EXPECT_EQ(path_of_url("file://otherhost/x.flac"), "");
	EXPECT_EQ(path_of_url("file:///bad%zzname%"), "/bad%zzname%");
	EXPECT_EQ(path_of_url(""), "");
}

TEST(PlayerImport, Rhythmbox) {
	const std::string songs = R"(<?xml version="1.0" standalone="yes"?>
<rhythmdb version="2.0">
  <entry type="song">
    <title>One &amp; Only</title>
    <artist>Ann</artist>
    <album>First</album>
    <location>file:///music/Ann/First/01%20One.flac</location>
    <play-count>7</play-count>
    <last-played>1690000000</last-played>
    <rating>4</rating>
  </entry>
  <entry type="song"><title>Two</title><location>file:///music/Ann/First/02%20Two.flac</location></entry>
  <entry type="iradio"><title>Some Radio</title><location>http://radio.example/live</location></entry>
  <entry type="podcast-post"><title>Talk</title><location>http://pod.example/1.mp3</location></entry>
  <entry type="song"><title>Gone</title></entry>
</rhythmdb>)";
	const std::string lists = R"(<?xml version="1.0"?>
<rhythmdb-playlists>
  <playlist name="My Music" show-browser="false" browser-position="180" search-type="search-match" type="automatic" sort-key="Artist" sort-direction="0"><conjunction/></playlist>
  <playlist name="Play Queue" show-browser="false" browser-position="180" search-type="search-match" type="queue"/>
  <playlist name="Evening &amp; Night" show-browser="false" browser-position="180" search-type="search-match" type="static">
    <location>file:///music/Ann/First/02%20Two.flac</location>
    <location>file:///music/Ann/First/01%20One.flac</location>
  </playlist>
</rhythmdb-playlists>)";
	const PlayerRecord r = parse_rhythmdb(songs, lists);
	EXPECT_EQ(r.kind, "rhythmbox");
	ASSERT_EQ(r.tracks.size(), 2u);
	EXPECT_EQ(r.tracks[0].title, "One & Only");
	EXPECT_EQ(r.tracks[0].path, "/music/Ann/First/01 One.flac");
	EXPECT_EQ(r.tracks[0].rating, 8);              // four stars of five
	EXPECT_EQ(r.tracks[0].plays, 7);
	EXPECT_EQ(r.tracks[0].last_played, 1690000000);
	EXPECT_EQ(r.tracks[1].rating, 0);
	EXPECT_EQ(r.left_out, 3);                      // the station, the podcast, the song without a place
	ASSERT_EQ(r.playlists.size(), 1u);
	EXPECT_EQ(r.playlists[0].name, "Evening & Night");
	ASSERT_EQ(r.playlists[0].entries.size(), 2u);
	EXPECT_EQ(r.playlists[0].entries[0].path, "/music/Ann/First/02 Two.flac");
}

// A rating too large for any number of stars is five stars, not whatever doubling it overflowed
// to (until 2026-12-11 it was doubled first: undefined behaviour, in practice no rating; the
// library's second pass of the audit of 2026-12-11).
// A rating in Rhythmbox's file beyond what Rhythmbox writes (0 to 5 stars) is the nearest that can
// be. Until 2026-12-11 a large one was doubled past what a number holds, which C++ leaves undefined,
// and on Windows cut to 32 bits first (the library's second pass of the audit of 2026-12-11).
TEST(PlayerImport, ARhythmboxRatingTooLarge) {
	const std::string songs = R"(<?xml version="1.0" standalone="yes"?>
<rhythmdb version="2.0">
  <entry type="song"><title>One</title><location>file:///music/one.flac</location><rating>5000000000000000000</rating></entry>
  <entry type="song"><title>Two</title><location>file:///music/two.flac</location><rating>-3</rating></entry>
  <entry type="song"><title>Three</title><location>file:///music/three.flac</location><rating>3000000000</rating></entry>
</rhythmdb>)";
	const PlayerRecord r = parse_rhythmdb(songs, "");
	ASSERT_EQ(r.tracks.size(), 3u);
	EXPECT_EQ(r.tracks[0].rating, 10);
	EXPECT_EQ(r.tracks[1].rating, 0);
	EXPECT_EQ(r.tracks[2].rating, 10);   // (more than a 32-bit long holds, as on Windows)
}

TEST(PlayerImport, ItunesAndMusicBee) {
	const std::string plist = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple Computer//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Major Version</key><integer>1</integer>
	<key>Application Version</key><string>12.13.2.3</string>
	<key>Music Folder</key><string>file://localhost/C:/Users/x/Music/iTunes/iTunes%20Media/</string>
	<key>Tracks</key>
	<dict>
		<key>101</key>
		<dict>
			<key>Track ID</key><integer>101</integer>
			<key>Name</key><string>One</string>
			<key>Artist</key><string>Ann</string>
			<key>Album</key><string>First</string>
			<key>Play Count</key><integer>12</integer>
			<key>Play Date</key><integer>3780000000</integer>
			<key>Play Date UTC</key><date>2023-10-01T20:15:00Z</date>
			<key>Skip Count</key><integer>2</integer>
			<key>Rating</key><integer>80</integer>
			<key>Location</key><string>file://localhost/C:/Users/x/Music/Ann/First/01%20One.flac</string>
		</dict>
		<key>102</key>
		<dict>
			<key>Track ID</key><integer>102</integer>
			<key>Name</key><string>Two</string>
			<key>Rating</key><integer>60</integer>
			<key>Rating Computed</key><true/>
			<key>Album Rating</key><integer>60</integer>
			<key>Location</key><string>file://localhost/C:/Users/x/Music/Ann/First/02%20Two.flac</string>
		</dict>
		<key>103</key>
		<dict>
			<key>Track ID</key><integer>103</integer>
			<key>Name</key><string>A Talk</string>
			<key>Podcast</key><true/>
			<key>Location</key><string>http://pod.example/1.mp3</string>
		</dict>
	</dict>
	<key>Playlists</key>
	<array>
		<dict><key>Name</key><string>Library</string><key>Master</key><true/><key>Visible</key><false/>
			<key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>
		<dict><key>Name</key><string>Music</string><key>Distinguished Kind</key><integer>4</integer>
			<key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>
		<dict><key>Name</key><string>Top Rated</string><key>Smart Info</key><data>AQEAAwAAAAIAAAAZ</data>
			<key>Playlist Items</key><array><dict><key>Track ID</key><integer>101</integer></dict></array></dict>
		<dict><key>Name</key><string>Old Ones</string><key>Folder</key><true/></dict>
		<dict><key>Name</key><string>Drive</string><key>Playlist ID</key><integer>9</integer>
			<key>Playlist Items</key><array>
				<dict><key>Track ID</key><integer>102</integer></dict>
				<dict><key>Track ID</key><integer>101</integer></dict>
				<dict><key>Track ID</key><integer>999</integer></dict>
			</array></dict>
	</array>
</dict>
</plist>)";
	const PlayerRecord r = parse_itunes_xml(plist);
	ASSERT_EQ(r.tracks.size(), 2u);
	EXPECT_EQ(r.left_out, 1);                      // the podcast
	EXPECT_EQ(r.tracks[0].path, "C:/Users/x/Music/Ann/First/01 One.flac");
	EXPECT_EQ(r.tracks[0].rating, 8);
	EXPECT_EQ(r.tracks[0].plays, 12);
	EXPECT_EQ(r.tracks[0].skips, 2);
	EXPECT_EQ(r.tracks[0].last_played, 1696191300);
	EXPECT_EQ(r.tracks[1].rating, 0);              // the album's rating, not the track's
	ASSERT_EQ(r.playlists.size(), 1u);
	EXPECT_EQ(r.playlists[0].name, "Drive");
	ASSERT_EQ(r.playlists[0].entries.size(), 2u);
	EXPECT_EQ(r.playlists[0].entries[0].title, "Two");

	// MusicBee writes the same list under its own folder; read from a file, it is said so.
	const fs::path dir = fresh_dir("musicbee");
	write_text(dir / "MusicBee" / "iTunes Music Library.xml", plist);
	const PlayerRecord bee = read_player((dir / "MusicBee" / "iTunes Music Library.xml").generic_string());
	EXPECT_EQ(bee.name, "MusicBee");
	EXPECT_EQ(bee.tracks.size(), 2u);
}

namespace {

// Strawberry's tables (data/schema/schema.sql, its version 31), as much of them as is read.
void write_strawberry(const fs::path& file) {
	fs::create_directories(file.parent_path());
	Db db(file.generic_string());
	db.exec(R"sql(
CREATE TABLE songs (title TEXT, album TEXT, artist TEXT, albumartist TEXT, track INTEGER, url TEXT NOT NULL, filetype INTEGER,
  playcount INTEGER NOT NULL DEFAULT 0, skipcount INTEGER NOT NULL DEFAULT 0, lastplayed INTEGER NOT NULL DEFAULT -1,
  lastseen INTEGER NOT NULL DEFAULT -1, rating INTEGER DEFAULT -1, unavailable INTEGER DEFAULT 0, source INTEGER NOT NULL DEFAULT 0);
CREATE TABLE playlists (name TEXT NOT NULL, last_played INTEGER NOT NULL DEFAULT -1, ui_order INTEGER NOT NULL DEFAULT 0,
  special_type TEXT, ui_path TEXT, is_favorite INTEGER NOT NULL DEFAULT 0, dynamic_playlist_type INTEGER, dynamic_playlist_backend TEXT,
  dynamic_playlist_data BLOB);
CREATE TABLE playlist_items (playlist INTEGER NOT NULL, type INTEGER NOT NULL DEFAULT 0, uuid TEXT, collection_id INTEGER, playlist_url TEXT,
  title TEXT, album TEXT, artist TEXT, url TEXT, rating INTEGER DEFAULT -1);
INSERT INTO songs (ROWID, title, artist, album, url, playcount, skipcount, lastplayed, rating) VALUES
  (1, 'One', 'Ann', 'First', 'file:///music/Ann/First/01%20One.flac', 5, 1, 1695000000, 0.9),
  (2, 'Two', 'Ann', 'First', 'file:///music/Ann/First/02%20Two.flac', 2, 0, -1, -1),
  (3, 'Side B', 'Dee', 'Disc', 'file:///music/Dee/Disc.iso', 1, 0, -1, 0.4);
INSERT INTO songs (title, url, playcount, unavailable) VALUES ('Lost', 'file:///music/Lost.flac', 3, 1);
INSERT INTO playlists (ROWID, name) VALUES (1, 'Morning');
INSERT INTO playlists (ROWID, name, special_type) VALUES (2, 'Playlist', 'playlist');
INSERT INTO playlist_items (playlist, type, collection_id, url) VALUES (1, 2, 2, NULL), (1, 0, NULL, 'file:///music/Ann/First/01%20One.flac'),
  (1, 0, NULL, 'http://radio.example/live'), (2, 2, 1, NULL);
)sql");
}

}  // namespace

TEST(PlayerImport, StrawberryIsReadFromACopy) {
	const fs::path dir = fresh_dir("strawberry");
	const fs::path file = dir / "strawberry.db";
	write_strawberry(file);
	const auto before = fs::last_write_time(file);
	const PlayerRecord r = read_player(file.generic_string());
	EXPECT_EQ(r.kind, "strawberry");
	ASSERT_EQ(r.tracks.size(), 3u);                // the one it lists as no longer there is left out
	EXPECT_EQ(r.tracks[0].rating, 9);              // 0.9 of five stars is four and a half
	EXPECT_EQ(r.tracks[0].plays, 5);
	EXPECT_EQ(r.tracks[0].skips, 1);
	EXPECT_EQ(r.tracks[0].last_played, 1695000000);
	EXPECT_EQ(r.tracks[1].rating, 0);
	EXPECT_EQ(r.tracks[1].last_played, 0);
	ASSERT_EQ(r.playlists.size(), 1u);             // its own "special" list is not the listener's
	EXPECT_EQ(r.playlists[0].name, "Morning");
	ASSERT_EQ(r.playlists[0].entries.size(), 2u);
	EXPECT_EQ(r.playlists[0].entries[0].path, "/music/Ann/First/02 Two.flac");
	EXPECT_EQ(r.left_out, 1);                      // the station in the list
	// Nothing was written beside the player's file, and the file is as it was.
	EXPECT_EQ(fs::last_write_time(file), before);
	size_t files = 0;
	for (const auto& e : fs::directory_iterator(dir)) files += e.is_regular_file();
	EXPECT_EQ(files, 1u);
}

TEST(PlayerImport, ClementineKodiAndMpd) {
	const fs::path dir = fresh_dir("others");
	{
		Db db((dir / "clementine.db").generic_string());
		db.exec("CREATE TABLE songs (title TEXT, album TEXT, artist TEXT, filename TEXT NOT NULL, playcount INTEGER NOT NULL DEFAULT 0,"
		        " lastplayed INTEGER, rating INTEGER, skipcount INTEGER NOT NULL DEFAULT 0, unavailable INTEGER DEFAULT 0);"
		        "INSERT INTO songs VALUES ('One', 'First', 'Ann', 'file:///music/Ann/First/01%20One.flac', 4, 1600000000, 1.0, 0, 0);"
		        "CREATE TABLE playlists (name TEXT NOT NULL, last_played INTEGER, special_type TEXT);"
		        "CREATE TABLE playlist_items (playlist INTEGER NOT NULL, type TEXT NOT NULL, library_id INTEGER, url TEXT, title TEXT, artist TEXT, album TEXT);"
		        "INSERT INTO playlists (ROWID, name) VALUES (1, 'Mix');"
		        "INSERT INTO playlist_items VALUES (1, 'Library', 1, NULL, NULL, NULL, NULL);");
	}
	const PlayerRecord c = read_player((dir / "clementine.db").generic_string());
	EXPECT_EQ(c.kind, "clementine");
	ASSERT_EQ(c.tracks.size(), 1u);
	EXPECT_EQ(c.tracks[0].rating, 10);
	EXPECT_EQ(c.tracks[0].plays, 4);
	ASSERT_EQ(c.playlists.size(), 1u);
	ASSERT_EQ(c.playlists[0].entries.size(), 1u);
	EXPECT_EQ(c.playlists[0].entries[0].path, "/music/Ann/First/01 One.flac");

	{
		Db db((dir / "MyMusic83.db").generic_string());
		db.exec("CREATE TABLE path (idPath INTEGER PRIMARY KEY, strPath TEXT, strHash TEXT);"
		        "CREATE TABLE song (idSong INTEGER PRIMARY KEY, idAlbum INTEGER, idPath INTEGER, strArtistDisp TEXT, strTitle TEXT,"
		        " strFileName TEXT, iTimesPlayed INTEGER NOT NULL DEFAULT 0, lastplayed VARCHAR(20) DEFAULT NULL, rating FLOAT NOT NULL DEFAULT 0,"
		        " userrating INTEGER NOT NULL DEFAULT 0);"
		        "INSERT INTO path VALUES (1, '/music/Ann/First/', ''), (2, 'smb://nas/music/Bob/Best/', '');"
		        "INSERT INTO song VALUES (1, 1, 1, 'Ann', 'Two', '02 Two.flac', 3, '2023-05-06 07:08:09', 9.5, 6),"
		        " (2, 2, 2, 'Bob', 'Intro', '01 Intro.flac', 1, NULL, 0, 0);");
	}
	const PlayerRecord k = read_player((dir / "MyMusic83.db").generic_string());
	EXPECT_EQ(k.kind, "kodi");
	ASSERT_EQ(k.tracks.size(), 2u);
	EXPECT_EQ(k.tracks[0].path, "/music/Ann/First/02 Two.flac");
	EXPECT_EQ(k.tracks[0].rating, 6);              // the listener's, not the one the tags gave
	EXPECT_EQ(k.tracks[0].plays, 3);
	EXPECT_GT(k.tracks[0].last_played, 1683000000);
	EXPECT_EQ(k.tracks[1].path, "smb://nas/music/Bob/Best/01 Intro.flac");

	{
		Db db((dir / "sticker.sql").generic_string());
		db.exec("CREATE TABLE sticker (type VARCHAR(255) NOT NULL, uri VARCHAR(255) NOT NULL, name VARCHAR(255) NOT NULL, value VARCHAR(255) NOT NULL);"
		        "INSERT INTO sticker VALUES ('song', 'Ann/First/01 One.flac', 'rating', '7'), ('song', 'Ann/First/01 One.flac', 'playCount', '11'),"
		        " ('song', 'Ann/First/02 Two.flac', 'lastPlayed', '1650000000'), ('song', 'Ann/First/02 Two.flac', 'other', 'x'),"
		        " ('playlist', 'Mix', 'rating', '9'), ('song', 'Ann/First/03 Three.flac', 'other', 'x');");
	}
	const PlayerRecord m = read_player((dir / "sticker.sql").generic_string());
	EXPECT_EQ(m.kind, "mpd");
	ASSERT_EQ(m.tracks.size(), 2u);
	EXPECT_EQ(m.tracks[0].path, "Ann/First/01 One.flac");
	EXPECT_EQ(m.tracks[0].rating, 7);
	EXPECT_EQ(m.tracks[0].plays, 11);
	EXPECT_EQ(m.tracks[1].last_played, 1650000000);
}

TEST(PlayerImport, WhatIsNoRecordIsSaidSo) {
	const fs::path dir = fresh_dir("none");
	write_text(dir / "notes.txt", "nothing of a player here");
	EXPECT_THROW(read_player((dir / "notes.txt").generic_string()), ImportError);
	EXPECT_THROW(read_player((dir / "not-there.db").generic_string()), ImportError);
	{
		Db db((dir / "other.db").generic_string());
		db.exec("CREATE TABLE things (a TEXT)");
	}
	EXPECT_THROW(read_player((dir / "other.db").generic_string()), ImportError);
	write_text(dir / "broken.db", std::string("SQLite format 3\0", 16) + std::string(5000, 'x'));
	EXPECT_THROW(read_player((dir / "broken.db").generic_string()), ImportError);
	// Text cut off anywhere is read as far as it goes.
	const std::string songs = "<rhythmdb><entry type=\"song\"><location>file:///a.flac</location><rating>5</rating></entry><entry type=\"song\"><loc";
	for (size_t n = 0; n <= songs.size(); ++n) parse_rhythmdb(songs.substr(0, n), songs.substr(0, n));
	EXPECT_EQ(parse_rhythmdb(songs, "").tracks.size(), 1u);
	const std::string plist = "<plist><dict><key>Tracks</key><dict><key>1</key><dict><key>Location</key><string>file:///a.flac</string></dict>";
	for (size_t n = 0; n <= plist.size(); ++n) parse_itunes_xml(plist.substr(0, n));
}

TEST(PlayerImport, PlayersAreFoundWhereTheyKeepTheirRecords) {
	const fs::path home = fresh_dir("home");
	write_strawberry(home / ".local/share/strawberry/strawberry/strawberry.db");
	write_text(home / ".kodi/userdata/Database/MyMusic82.db", "old");
	write_text(home / ".kodi/userdata/Database/MyMusic83.db", "new");
	write_text(home / ".kodi/userdata/Database/MyVideos131.db", "films");
	write_text(home / ".var/app/org.gnome.Rhythmbox3/data/rhythmbox/rhythmdb.xml", "<rhythmdb/>");
	test_system::unset_variable("XDG_DATA_HOME");
	test_system::unset_variable("XDG_CONFIG_HOME");
	const std::vector<PlayerSource> found = find_players(home.generic_string());
	Names names;
	for (const PlayerSource& p : found) names.push_back(p.name + " " + fs::path(p.file).filename().generic_string());
	EXPECT_EQ(names, (Names{"Strawberry strawberry.db", "Rhythmbox (Flatpak) rhythmdb.xml", "Kodi MyMusic83.db"}));
}

// A record's file that is not in the library, found by the end of its path (folder and name) at
// a song of the library that the record calls something else: another song, not this one. Until
// 2026-12-11 its plays and rating went to the library's song (the library's second pass of the
// audit of 2026-12-11).
TEST(PlayerImport, TheSameFolderAndNameIsNotTheSameSongByAnotherTitle) {
	Shelf shelf;
	PlayerRecord r;
	r.kind = "test";
	r.name = "Test Player";
	ImportedTrack other = imported("/archive/Eve/First/02 Two.flac", 8, 5, 0, "Something Else");
	other.artist = "Eve";
	ImportedTrack same = imported("/archive/Ann/First/01 One.flac", 6, 2, 0, "One");
	same.artist = "Ann";
	r.tracks = {other, same};
	ImportedPlaylist list;
	list.name = "Elsewhere";
	list.entries = {other, same};
	r.playlists = {list};
	const ImportReport done = shelf.lib.import_player(r, true);
	EXPECT_EQ(done.matched, 1);
	EXPECT_EQ(done.unclear, 1);
	EXPECT_EQ(shelf.row("Two").play_count, 0);
	EXPECT_EQ(shelf.row("Two").rating, 0);
	EXPECT_EQ(shelf.row("One").play_count, 2);
	EXPECT_EQ(done.entries_left_out, 1);
}

// A record that says only where its files lie (MPD's stickers) goes by the whole path.
TEST(PlayerImport, ARecordWithoutNamesGoesByTheWholePath) {
	Shelf shelf;
	PlayerRecord r;
	r.kind = "test";
	r.name = "Test Player";
	r.tracks = {imported("Eve/First/02 Two.flac", 8, 5, 0, ""), imported("Ann/First/01 One.flac", 6, 2, 0, "")};
	const ImportReport done = shelf.lib.import_player(r, true);
	EXPECT_EQ(done.matched, 1);
	EXPECT_EQ(done.unclear, 1);
	EXPECT_EQ(shelf.row("Two").play_count, 0);
	EXPECT_EQ(shelf.row("One").play_count, 2);
	EXPECT_EQ(shelf.row("One").rating, 6);
}

TEST(PlayerImport, TakenIntoTheLibrary) {
	Shelf shelf;
	shelf.lib.set_rating(shelf.track("Two"), 4);
	shelf.lib.count_play(shelf.track("Two"));       // played here once, at the library's clock
	PlayerRecord r;
	r.kind = "test";
	r.name = "Test Player";
	r.tracks = {
		imported("/music/Ann/First/01 One.flac", 8, 5, 1600000000),               // the same path
		imported("C:/Users/x/Music/ann/first/02 TWO.flac", 10, 3, 1800000000),    // another computer, other capitals
		imported("E:/Best/01 Intro.flac", 6, 1),                                   // two albums have such a file
		imported("Dee/Disc.iso", 6, 2, 0, "side b"),                               // a track of a disc image, by its title
		imported("Dee/Disc.iso", 6, 2, 0, "Side C"),
		imported("/elsewhere/Song.flac", 6, 2),
	};
	ImportedPlaylist list;
	list.name = "Drive";
	list.entries = {imported("C:/Users/x/Music/Ann/First/02 Two.flac", 0, 0), imported("/nothing.flac", 0, 0), imported("/music/Ann/First/01 One.flac", 0, 0)};
	r.playlists = {list};

	// First what it would do: nothing is changed.
	const ImportReport plan = shelf.lib.import_player(r, false);
	EXPECT_EQ(plan.player, "Test Player");
	EXPECT_EQ(plan.tracks, 6);
	EXPECT_EQ(plan.matched, 3);
	EXPECT_EQ(plan.unmatched, 1);
	EXPECT_EQ(plan.unclear, 2);
	EXPECT_EQ(plan.ratings, 2);                    // One and Side B; Two has its own
	EXPECT_EQ(plan.ratings_kept, 1);
	EXPECT_EQ(plan.plays, 10);
	EXPECT_EQ(plan.last_played, 2);                // One had none; Two's is later there than here
	ASSERT_EQ(plan.playlists.size(), 1u);
	EXPECT_EQ(plan.playlists[0], (std::pair<std::string, int>{"Drive", 2}));
	EXPECT_EQ(plan.entries_left_out, 1);
	EXPECT_EQ(plan.unmatched_examples, (Names{"E:/Best/01 Intro.flac", "Dee/Disc.iso", "/elsewhere/Song.flac"}));      // (of the disc, "Side C")
	EXPECT_EQ(shelf.row("One").play_count, 0);
	EXPECT_EQ(shelf.lib.find_playlist("Drive"), 0);

	const ImportReport done = shelf.lib.import_player(r, true);
	EXPECT_EQ(done.plays, plan.plays);
	TrackRow one = shelf.row("One"), two = shelf.row("Two"), side_b = shelf.row("Side B");
	EXPECT_EQ(one.rating, 8);
	EXPECT_EQ(one.play_count, 5);
	EXPECT_EQ(one.last_played, 1600000000);
	EXPECT_EQ(two.rating, 4);                      // the listener's own rating here stays
	EXPECT_EQ(two.play_count, 4);
	EXPECT_EQ(two.last_played, 1800000000);
	EXPECT_EQ(side_b.rating, 6);
	EXPECT_EQ(side_b.play_count, 2);
	EXPECT_EQ(shelf.row("Side A").play_count, 0);
	EXPECT_EQ(shelf.row("Intro", "Bob").play_count, 0);
	EXPECT_EQ(shelf.playlist("Drive"), (Names{"Two", "One"}));

	// The same record again adds nothing; played there since, it adds what was played since.
	const ImportReport again = shelf.lib.import_player(r, true);
	EXPECT_EQ(again.plays, 0);
	EXPECT_EQ(again.ratings, 0);
	EXPECT_EQ(again.playlists.size(), 0u);
	EXPECT_EQ(again.playlists_there, (Names{"Drive"}));
	EXPECT_EQ(shelf.row("One").play_count, 5);
	r.tracks[0].plays = 7;
	EXPECT_EQ(shelf.lib.import_player(r, true).plays, 2);
	EXPECT_EQ(shelf.row("One").play_count, 7);
	EXPECT_EQ(shelf.lib.playlists().size(), 1u);
	// Another player's record counts for itself.
	r.kind = "other";
	EXPECT_EQ(shelf.lib.import_player(r, true).plays, 12);
}

TEST(PlayerImport, AStrawberryRecordFromFileToLibrary) {
	Shelf shelf;
	const fs::path dir = fresh_dir("whole");
	write_strawberry(dir / "strawberry.db");
	const ImportReport report = shelf.lib.import_player(read_player((dir / "strawberry.db").generic_string()), true);
	EXPECT_EQ(report.matched, 3);
	EXPECT_EQ(shelf.row("One").rating, 9);
	EXPECT_EQ(shelf.row("Side B").rating, 4);
	EXPECT_EQ(shelf.row("Side B").play_count, 1);
	EXPECT_EQ(shelf.playlist("Morning"), (Names{"Two", "One"}));
}

// A rating another program wrote into a file: taken for a new track, and whenever the file says
// something other than at its last reading; the listener's own rating here is not undone by a
// file that says what it said before. A library from before (nothing noted) keeps the listener's.
TEST(PlayerImport, RatingsInTheFiles) {
	const std::string db = (fresh_dir("file-ratings") / "library.db").generic_string();
	auto lib_ptr = std::make_unique<Library>(db);
	const int64_t root = lib_ptr->add_root("/music");
	FileRecord f = song("One", "Ann", "First", 1);
	const auto store = [&](int in_file) {
		Library& lib = *lib_ptr;
		f.tracks[0].tags.rating = in_file;
		++f.mtime;
		lib.begin();
		lib.store(root, "One.flac", f);
		lib.finish_changes();
		lib.commit();
		TrackRow t;
		for (const TrackRow& r : lib.tracks_where(TrackQuery{})) t = r;
		return t;
	};
	TrackRow t = store(6);
	EXPECT_EQ(t.rating, 6);
	lib_ptr->set_rating(t.id, 8);                           // the listener's own
	EXPECT_EQ(store(6).rating, 8);                     // the file says what it said: the listener's stays
	EXPECT_EQ(store(10).rating, 10);                   // another program rated it anew
	EXPECT_EQ(store(0).rating, 0);                     // and took it away, with nothing changed here since
	EXPECT_EQ(store(4).rating, 4);
	lib_ptr->set_rating(t.id, 2);
	EXPECT_EQ(store(0).rating, 2);                     // taken out of the file, but rated here since: stays
	// Never read since the library had this (an older library): the listener's rating stays,
	// a track without one gets the file's.
	lib_ptr.reset();
	Db(db).exec("UPDATE tracks SET file_rating = NULL");
	lib_ptr = std::make_unique<Library>(db);
	EXPECT_EQ(store(9).rating, 2);
	EXPECT_EQ(store(7).rating, 7);
}
