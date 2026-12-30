// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The library database, fed with records as the scanner would bring them (no files needed).
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "library/db.h"
#include "library/library.h"
#include "library/profile_backup.h"
#include "library/text.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

// One track as a file of its own.
struct Song {
	std::string title, artist, album;
	int track = 0;
	std::string album_artist = {};
	int disc = 0;
	std::string date = "1977";
	Names genres = {"Rock"};
	Names composers = {};
	double seconds = 200;
	std::string format = "FLAC";
	int rate = 44100, bits = 16;
	std::string work = {}, movement = {};
	int movement_number = 0;

	FileRecord record() const {
		FileRecord f;
		f.size = 1000 + track;
		f.mtime = 5000;
		TrackRecord t;
		t.tags.title = title;
		if (!artist.empty()) t.tags.artists = {artist};
		t.tags.album = album;
		t.tags.track = track;
		if (!album_artist.empty()) t.tags.album_artists = {album_artist};
		t.tags.disc = disc;
		t.tags.date = date;
		t.tags.genres = genres;
		t.tags.composers = composers;
		t.tags.work = work;
		t.tags.movement = movement;
		t.tags.movement_number = movement_number;
		t.audio.seconds = seconds;
		t.audio.format = format;
		t.audio.rate = rate;
		t.audio.bits = bits;
		t.audio.channels = 2;
		t.audio.lossless = format != "MP3";
		t.audio.kbps = format == "MP3" ? 320 : 0;
		f.tracks.push_back(t);
		return f;
	}
};

Names titles(const std::vector<TrackRow>& rows) {
	Names out;
	for (const TrackRow& r : rows) out.push_back(r.title);
	return out;
}
Names titles(const std::vector<AlbumRow>& rows) {
	Names out;
	for (const AlbumRow& r : rows) out.push_back(r.title);
	return out;
}
Names names(const std::vector<PersonRow>& rows) {
	Names out;
	for (const PersonRow& r : rows) out.push_back(r.name);
	return out;
}

// A small collection: two albums by one artist, a compilation, a set of two discs, a loose track.
struct Shelf {
	Library lib{":memory:"};
	int64_t root = 0;
	int64_t clock = 1000000;
	Shelf() {
		lib.set_clock([this] { return clock; });
		root = lib.add_root("/music");
		lib.begin();
		lib.store(root, "David Bowie/Low/01 Speed of Life.flac", Song{"Speed of Life", "David Bowie", "Low", 1, "David Bowie"}.record());
		lib.store(root, "David Bowie/Low/02 Breaking Glass.flac", Song{"Breaking Glass", "David Bowie", "Low", 2, "David Bowie"}.record());
		lib.store(root, "David Bowie/Low/03 Sound and Vision.flac", Song{"Sound and Vision", "David Bowie", "Low", 3, "David Bowie"}.record());
		lib.store(root, "David Bowie/Heroes/01 Beauty and the Beast.flac", Song{"Beauty and the Beast", "David Bowie", "\"Heroes\"", 1, "David Bowie", 0, "1977-10-14"}.record());
		lib.store(root, "David Bowie/Heroes/03 Heroes.flac", Song{"\"Heroes\"", "David Bowie", "\"Heroes\"", 3, "David Bowie", 0, "1977-10-14", {"Rock", "Art Rock"}, {"David Bowie", "Brian Eno"}}.record());
		// A compilation whose files name no album artist.
		lib.store(root, "Various/Café Sounds/01.mp3", Song{"Águas de Março", "Elis Regina", "Café Sounds", 1, "", 0, "1999", {"Bossa Nova"}, {}, 215, "MP3"}.record());
		lib.store(root, "Various/Café Sounds/02.mp3", Song{"Björk Song", "Björk", "Café Sounds", 2, "", 0, "1999", {"Pop"}, {}, 180, "MP3"}.record());
		lib.store(root, "Various/Café Sounds/03.mp3", Song{"Wave", "Antônio Carlos Jobim", "Café Sounds", 3, "", 0, "1999", {"Bossa Nova"}, {}, 175, "MP3"}.record());
		// Two discs in folders of their own, tagged the old way: the disc is in the album's title.
		lib.store(root, "The Beatles/The Beatles/CD1/01.flac", Song{"Back in the U.S.S.R.", "The Beatles", "The Beatles (Disc 1)", 1, "The Beatles", 0, "1968", {"Rock"}, {}, 163, "FLAC", 96000, 24}.record());
		lib.store(root, "The Beatles/The Beatles/CD1/02.flac", Song{"Dear Prudence", "The Beatles", "The Beatles (Disc 1)", 2, "The Beatles", 0, "1968", {"Rock"}, {}, 235, "FLAC", 96000, 24}.record());
		lib.store(root, "The Beatles/The Beatles/CD2/01.flac", Song{"Birthday", "The Beatles", "The Beatles (Disc 2)", 1, "The Beatles", 0, "1968", {"Rock"}, {}, 162, "FLAC", 96000, 24}.record());
		// A track that names no album.
		lib.store(root, "loose/Sinnerman.flac", Song{"Sinnerman", "Nina Simone", "", 0, "", 0, "1965", {"Jazz"}}.record());
		lib.finish_changes();
		lib.commit();
	}
	int64_t album_id(const std::string& title) {
		for (const AlbumRow& a : lib.albums())
			if (a.title == title) return a.id;
		return 0;
	}
	int64_t track_id(const std::string& title) {
		const SearchResult found = lib.search(title);
		for (const TrackRow& t : found.tracks)
			if (t.title == title) return t.id;
		return 0;
	}
};

}  // namespace

TEST(LibraryText, NamesAreComparedAsAListenerWould) {
	EXPECT_EQ(fold("Björk"), "bjork");
	EXPECT_EQ(fold("SIGUR RÓS"), fold("Sigur Ros"));
	EXPECT_EQ(fold("AC/DC"), "ac dc");
	EXPECT_EQ(fold("Straße"), "strasse");
	EXPECT_EQ(fold("Mötley Crüe"), "motley crue");
	EXPECT_EQ(fold("Ｑｕｅｅｎ"), "queen");
	EXPECT_EQ(fold("Æon Flux & Œuvres"), "aeon flux oeuvres");
	EXPECT_EQ(fold("  Hello,   World! "), "hello world");
	EXPECT_EQ(fold("Don’t Stop"), fold("Don't Stop"));            // a curly apostrophe is an apostrophe
	EXPECT_EQ(fold("Ελληνικά"), fold("ελληνικα"));
	EXPECT_EQ(fold("ЖИЗНЬ"), "жизнь");
	EXPECT_EQ(fold("日本の音楽"), "日本の音楽");
	EXPECT_EQ(fold("Việt Nam"), "viet nam");
	EXPECT_EQ(fold("bad \xFF byte"), "bad byte");
	EXPECT_EQ(fold(""), "");
	EXPECT_EQ(fold("!!!"), "");
	EXPECT_EQ(fold_words("Kind of  Blue!"), (Names{"kind", "of", "blue"}));

	EXPECT_EQ(sort_key("The Beatles"), "beatles");
	EXPECT_EQ(sort_key("The"), "the");
	EXPECT_LT(sort_key("Symphony No. 2"), sort_key("Symphony No. 10"));
	EXPECT_LT(sort_key("Track 9"), sort_key("Track 010"));
	EXPECT_LT(sort_key("Élan"), sort_key("Emerson"));
}

TEST(LibraryText, DiscsOfASet) {
	EXPECT_EQ(album_folder("Artist/Album/CD1"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album/Disc 02"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album (Disc 2)"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album [CD2]"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album - CD 2"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/ABCD 2"), "Artist/ABCD 2");
	EXPECT_EQ(album_folder("Artist/1984"), "Artist/1984");
	EXPECT_EQ(album_folder("CD1"), "");
	EXPECT_EQ(album_folder(""), "");
	// Folders as collectors name them.
	EXPECT_EQ(album_folder("Artist/Album/Disc 1 of 2"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album/CD2 - Sessions Part 1"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album/Disc 2 (Bonus)"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album/SACD 1"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/Album - CD2 - Live"), "Artist/Album");
	EXPECT_EQ(album_folder("Artist/CDs"), "Artist/CDs");
	EXPECT_EQ(album_folder("Artist/CD 1984"), "Artist/CD 1984");
	EXPECT_EQ(album_folder("Artist/Discovery"), "Artist/Discovery");
	EXPECT_EQ(album_folder("Artist/Disco 2"), "Artist/Disco 2");
	EXPECT_EQ(album_folder("Artist/Album/Cdr"), "Artist/Album/Cdr");
	int disc = -1;
	EXPECT_EQ(without_disc_suffix("The Wall (Disc 2)", disc), "The Wall");
	EXPECT_EQ(disc, 2);
	EXPECT_EQ(without_disc_suffix("Greatest Hits CD1", disc), "Greatest Hits");
	EXPECT_EQ(disc, 1);
	EXPECT_EQ(without_disc_suffix("Anthology [Disk 03]", disc), "Anthology");
	EXPECT_EQ(disc, 3);
	EXPECT_EQ(without_disc_suffix("The Wall", disc), "The Wall");
	EXPECT_EQ(disc, 0);
	EXPECT_EQ(without_disc_suffix("Disc 1", disc), "Disc 1");       // nothing would be left: that is its name
	EXPECT_EQ(disc, 0);
	EXPECT_EQ(without_disc_suffix("Live at CBGB 1977", disc), "Live at CBGB 1977");
	EXPECT_EQ(without_disc_suffix("Album (Disc 2", disc), "Album");
	EXPECT_EQ(without_disc_suffix("Album Disc 2)", disc), "Album Disc 2)");
	// The disc's own name comes along.
	std::string name = "?";
	EXPECT_EQ(without_disc_suffix("Adventures Beyond (Disc 1 - Orbit)", disc, &name), "Adventures Beyond");
	EXPECT_EQ(disc, 1);
	EXPECT_EQ(name, "Orbit");
	EXPECT_EQ(without_disc_suffix("Anthology - CD 2 - The Later Years", disc, &name), "Anthology");
	EXPECT_EQ(disc, 2);
	EXPECT_EQ(name, "The Later Years");
	EXPECT_EQ(without_disc_suffix("Anthology: Disc 3: Rarities", disc, &name), "Anthology");
	EXPECT_EQ(name, "Rarities");
	EXPECT_EQ(without_disc_suffix("The Wall (Disc 2 of 2)", disc, &name), "The Wall");
	EXPECT_EQ(disc, 2);
	EXPECT_EQ(name, "");
	EXPECT_EQ(without_disc_suffix("Live (CD 1/3)", disc, &name), "Live");
	EXPECT_EQ(disc, 1);
	EXPECT_EQ(without_disc_suffix("Compact Disc 1 Sampler", disc), "Compact Disc 1 Sampler");    // words go on behind it: part of the name
	EXPECT_EQ(without_disc_suffix("My CD 2 You", disc), "My CD 2 You");
	EXPECT_EQ(without_disc_suffix("Disc 1 - Orbit", disc), "Disc 1 - Orbit");

	EXPECT_EQ(format_label("FLAC", 44100, 16, 0, true), "FLAC 16/44.1");
	EXPECT_EQ(format_label("FLAC", 96000, 24, 0, true), "FLAC 24/96");
	EXPECT_EQ(format_label("DSF", 2822400, 1, 0, true), "DSD64");
	EXPECT_EQ(format_label("DSDIFF", 11289600, 1, 0, true), "DSD256");
	EXPECT_EQ(format_label("MP3", 44100, 0, 320, false), "MP3 320k");
	EXPECT_EQ(format_label("Vorbis", 44100, 0, 0, false), "Vorbis");
}

TEST(Library, AlbumsArePutTogetherFromTheirTracks) {
	Shelf shelf;
	Library& lib = shelf.lib;
	const std::vector<AlbumRow> albums = lib.albums();
	// By artist ("The Beatles" under B, the compilation under V), then by year and title.
	ASSERT_EQ(titles(albums), (Names{"The Beatles", "\"Heroes\"", "Low", "Café Sounds"}));

	const AlbumRow& beatles = albums[0];
	EXPECT_EQ(beatles.artist, "The Beatles");
	EXPECT_EQ(beatles.tracks, 3);
	EXPECT_EQ(beatles.discs, 2);                                   // two folders and "(Disc n)" in the titles: one album
	EXPECT_DOUBLE_EQ(beatles.seconds, 163 + 235 + 162);
	EXPECT_EQ(beatles.format, "FLAC 24/96");
	EXPECT_EQ(beatles.year, 1968);
	EXPECT_FALSE(beatles.compilation);
	EXPECT_EQ(titles(lib.album_tracks(beatles.id)), (Names{"Back in the U.S.S.R.", "Dear Prudence", "Birthday"}));
	EXPECT_EQ(lib.album_tracks(beatles.id)[2].disc, 2);

	const AlbumRow& heroes = albums[1];
	EXPECT_EQ(heroes.date, "1977-10-14");
	EXPECT_EQ(heroes.year, 1977);
	EXPECT_EQ(heroes.format, "FLAC 16/44.1");

	const AlbumRow& cafe = albums[3];
	EXPECT_EQ(cafe.artist, "Various Artists");
	EXPECT_TRUE(cafe.compilation);
	EXPECT_EQ(cafe.tracks, 3);
	EXPECT_EQ(cafe.format, "MP3");

	const std::vector<TrackRow> low = lib.album_tracks(shelf.album_id("Low"));
	ASSERT_EQ(low.size(), 3u);
	EXPECT_EQ(low[0].path, "/music/David Bowie/Low/01 Speed of Life.flac");
	EXPECT_EQ(low[0].ref().path, low[0].path);
	EXPECT_EQ(low[0].ref().subtrack, -1);
	EXPECT_EQ(low[0].album, "Low");
	EXPECT_EQ(low[0].album_artist, "David Bowie");
	EXPECT_EQ(low[0].format_label(), "FLAC 16/44.1");
	EXPECT_EQ(low[2].track, 3);

	// Other orders, and a selection.
	AlbumQuery by_title;
	by_title.order = AlbumQuery::Order::Title;
	EXPECT_EQ(titles(lib.albums(by_title)), (Names{"The Beatles", "Café Sounds", "\"Heroes\"", "Low"}));
	AlbumQuery newest;
	newest.order = AlbumQuery::Order::Year;
	newest.descending = true;
	newest.limit = 2;
	EXPECT_EQ(titles(lib.albums(newest)), (Names{"Café Sounds", "\"Heroes\""}));
	AlbumQuery sixties;
	sixties.year_from = 1960;
	sixties.year_to = 1969;
	EXPECT_EQ(titles(lib.albums(sixties)), (Names{"The Beatles"}));

	const LibrarySummary sum = lib.summary();
	EXPECT_EQ(sum.tracks, 12);
	EXPECT_EQ(sum.albums, 4);
	EXPECT_EQ(sum.files, 12);
	EXPECT_EQ(sum.missing_files, 0);
	ASSERT_GE(sum.formats.size(), 2u);
	EXPECT_EQ(sum.formats[0].first, "FLAC");
	EXPECT_EQ(sum.formats[0].second, 9);
}

TEST(Library, PeopleAndGenres) {
	Shelf shelf;
	Library& lib = shelf.lib;
	// The list of album artists: one entry for the compilation, and the artist of the loose track.
	const std::vector<PersonRow> album_artists = lib.people(Role::AlbumArtist);
	EXPECT_EQ(names(album_artists), (Names{"The Beatles", "David Bowie", "Nina Simone", "Various Artists"}));
	EXPECT_EQ(album_artists[1].albums, 2);
	EXPECT_EQ(album_artists[1].tracks, 5);
	// The list of all artists has everybody.
	EXPECT_EQ(names(lib.people(Role::Artist)), (Names{"Antônio Carlos Jobim", "The Beatles", "Björk", "David Bowie", "Elis Regina", "Nina Simone"}));
	EXPECT_EQ(names(lib.people(Role::Composer)), (Names{"Brian Eno", "David Bowie"}));

	AlbumQuery of_bowie;
	of_bowie.person = album_artists[1].id;
	EXPECT_EQ(titles(lib.albums(of_bowie)), (Names{"\"Heroes\"", "Low"}));
	int64_t eno = 0;
	for (const PersonRow& p : lib.people(Role::Composer))
		if (p.name == "Brian Eno") eno = p.id;
	EXPECT_EQ(titles(lib.person_tracks(eno, Role::Composer)), (Names{"\"Heroes\""}));

	const std::vector<GenreRow> genres = lib.genres();
	Names genre_names;
	for (const GenreRow& g : genres) genre_names.push_back(g.name);
	EXPECT_EQ(genre_names, (Names{"Art Rock", "Bossa Nova", "Jazz", "Pop", "Rock"}));
	AlbumQuery bossa;
	bossa.genre = genres[1].id;
	EXPECT_EQ(titles(lib.albums(bossa)), (Names{"Café Sounds"}));

	// However the files say "various artists", it is one entry.
	lib.store(shelf.root, "Soundtracks/Top/01.flac", Song{"Danger Zone", "Kenny Loggins", "Top Gun", 1, "VARIOUS"}.record());
	lib.store(shelf.root, "Domace/Hitovi/01.flac", Song{"Pjesma", "Netko", "Hitovi", 1, "Razni izvođači"}.record());
	lib.finish_changes();
	EXPECT_EQ(names(lib.people(Role::AlbumArtist)), (Names{"The Beatles", "David Bowie", "Nina Simone", "Various Artists"}));
	for (const AlbumRow& a : lib.albums())
		if (a.title == "Top Gun" || a.title == "Hitovi") {
			EXPECT_EQ(a.artist, "Various Artists");
			EXPECT_TRUE(a.compilation);
		}
	EXPECT_TRUE(means_various_artists("V.A."));
	EXPECT_FALSE(means_various_artists("Various Cruelties"));

	// The same name in other capitals or without its accents is the same person.
	lib.store(shelf.root, "loose/other.flac", Song{"Jóga", "BJORK", "", 0}.record());
	lib.finish_changes();
	int bjorks = 0;
	for (const PersonRow& p : lib.people(Role::Artist))
		if (fold(p.name) == "bjork") {
			++bjorks;
			EXPECT_EQ(p.name, "Björk");                           // as it was written first
			EXPECT_EQ(p.tracks, 2);
		}
	EXPECT_EQ(bjorks, 1);
}

TEST(Library, Search) {
	Shelf shelf;
	Library& lib = shelf.lib;
	// The beginning of words, in any order, from the title, the artist and the album together.
	EXPECT_EQ(titles(lib.search("bow sound").tracks), (Names{"Sound and Vision"}));
	EXPECT_EQ(titles(lib.search("VISION low").tracks), (Names{"Sound and Vision"}));
	EXPECT_EQ(titles(lib.search("hero").tracks), (Names{"\"Heroes\"", "Beauty and the Beast"}));          // the title before the album
	EXPECT_EQ(titles(lib.search("hero", 1).tracks), (Names{"\"Heroes\""}));
	// Artist, album artist and composer credits for one track count once.
	const auto bowie = lib.search("bowie", 1);
	ASSERT_EQ(bowie.people.size(), 1u);
	EXPECT_EQ(bowie.people.front().tracks, 5);
	EXPECT_EQ(bowie.people.front().albums, 2);
	// Accents and capitals do not matter, in either direction.
	EXPECT_EQ(titles(lib.search("aguas marco").tracks), (Names{"Águas de Março"}));
	EXPECT_EQ(titles(lib.search("BJÖRK").tracks), (Names{"Björk Song"}));
	EXPECT_EQ(titles(lib.search("cafe").albums), (Names{"Café Sounds"}));
	EXPECT_EQ(names(lib.search("jobim").people), (Names{"Antônio Carlos Jobim"}));
	EXPECT_EQ(names(lib.search("antonio car").people), (Names{"Antônio Carlos Jobim"}));
	// By composer, by genre, by the file's name.
	EXPECT_EQ(titles(lib.search("eno").tracks), (Names{"\"Heroes\""}));
	EXPECT_EQ(titles(lib.search("jazz").tracks), (Names{"Sinnerman"}));
	EXPECT_EQ(titles(lib.search("breaking").tracks), (Names{"Breaking Glass"}));
	// An album is found by its title and artist; a person by name.
	const SearchResult beatles = lib.search("beatles");
	EXPECT_EQ(titles(beatles.albums), (Names{"The Beatles"}));
	EXPECT_EQ(names(beatles.people), (Names{"The Beatles"}));
	EXPECT_EQ(beatles.tracks.size(), 3u);
	EXPECT_EQ(titles(lib.search("bowie low").albums), (Names{"Low"}));
	// Every word has to be found.
	EXPECT_TRUE(lib.search("bowie prudence").tracks.empty());
	EXPECT_TRUE(lib.search("zzz").tracks.empty());
	// Nothing to look for, and signs that mean something to the database.
	EXPECT_TRUE(lib.search("").tracks.empty());
	EXPECT_TRUE(lib.search("  ?! ").tracks.empty());
	EXPECT_EQ(titles(lib.search("\"heroes\" OR * NEAR( % _").tracks), Names{});
	EXPECT_EQ(titles(lib.search("u.s.s.r").tracks), (Names{"Back in the U.S.S.R."}));
	EXPECT_EQ(lib.search("bowie", 2).tracks.size(), 2u);
}

// Chinese, Japanese and Thai are written without spaces between words: a search finds what is
// typed anywhere inside a run of such letters, in the order typed. Made-up names.
// A band whose name is signs alone is among the artists, and found by them.
TEST(Library, ABandNamedInSignsAlone) {
	Shelf shelf;
	Library& lib = shelf.lib;
	lib.begin();
	lib.store(shelf.root, "chk/01.flac", Song{"Heart of Hearts", "!!!", "Myth Takes", 1, "!!!", 0, "2007", {"Rock"}}.record());
	lib.store(shelf.root, "pm/01.flac", Song{"Steal the Blueprints", "+/-", "Xs on Your Eyes", 1, "+/-", 0, "2008", {"Rock"}}.record());
	lib.commit();
	lib.finish_changes();
	Names artists;
	for (const PersonRow& p : lib.people(Role::AlbumArtist)) artists.push_back(p.name);
	EXPECT_NE(std::find(artists.begin(), artists.end(), "!!!"), artists.end());
	EXPECT_NE(std::find(artists.begin(), artists.end(), "+/-"), artists.end());
	const SearchResult found = lib.search(" !!! ");
	ASSERT_EQ(found.people.size(), 1u);
	EXPECT_EQ(found.people[0].name, "!!!");
	ASSERT_EQ(found.albums.size(), 1u);
	EXPECT_EQ(found.albums[0].title, "Myth Takes");
	EXPECT_EQ(titles(found.tracks), (Names{"Heart of Hearts"}));
	EXPECT_TRUE(lib.search("%").tracks.empty());
	EXPECT_TRUE(lib.search("  ").people.empty());
}

TEST(Library, SearchInScriptsWrittenWithoutSpaces) {
	Shelf shelf;
	Library& lib = shelf.lib;
	lib.begin();
	lib.store(shelf.root, "jp/01.flac", Song{"群青日和の朝", "東京事変楽団", "大人の時間", 1, "東京事変楽団", 0, "2004", {"ロック"}}.record());
	lib.store(shelf.root, "jp/02.flac", Song{"ありあまる夜", "東京事変楽団", "大人の時間", 2, "東京事変楽団", 0, "2004", {"ロック"}}.record());
	lib.store(shelf.root, "zh/01.flac", Song{"月亮代表我的心声", "邓丽君乐队", "甜蜜蜜之歌", 1, "邓丽君乐队", 0, "1979", {"流行"}}.record());
	lib.store(shelf.root, "th/01.flac", Song{"สวัสดีครับเพื่อน", "วงดนตรีไทย", "เพลงไทยใหม่", 1, "วงดนตรีไทย", 0, "2010", {"Pop"}}.record());
	lib.store(shelf.root, "mixed/01.flac", Song{"Tokyo夜景Lights", "Mixed Band", "Mixed Album", 1, "Mixed Band"}.record());
	lib.commit();
	lib.finish_changes();
	// Inside a run of letters, from the title, the artist, the album, the genre.
	EXPECT_EQ(titles(lib.search("日和").tracks), (Names{"群青日和の朝"}));
	EXPECT_EQ(titles(lib.search("事変").tracks), (Names{"ありあまる夜", "群青日和の朝"}));       // equally good: in the order of their names
	EXPECT_EQ(titles(lib.search("あまる").tracks), (Names{"ありあまる夜"}));
	EXPECT_EQ(titles(lib.search("代表").tracks), (Names{"月亮代表我的心声"}));
	EXPECT_EQ(titles(lib.search("丽君").tracks), (Names{"月亮代表我的心声"}));
	EXPECT_EQ(titles(lib.search("ครับ").tracks), (Names{"สวัสดีครับเพื่อน"}));
	EXPECT_EQ(titles(lib.search("ไทยใหม่").tracks), (Names{"สวัสดีครับเพื่อน"}));
	EXPECT_EQ(titles(lib.search("ロック 朝").tracks), (Names{"群青日和の朝"}));
	// The letters side by side and in that order, not anywhere.
	EXPECT_TRUE(lib.search("変事").tracks.empty());
	EXPECT_TRUE(lib.search("日朝").tracks.empty());
	// Mixed with Latin letters, either way.
	EXPECT_EQ(titles(lib.search("夜景").tracks), (Names{"Tokyo夜景Lights"}));
	EXPECT_EQ(titles(lib.search("tokyo").tracks), (Names{"Tokyo夜景Lights"}));
	EXPECT_EQ(titles(lib.search("tokyo夜").tracks), (Names{"Tokyo夜景Lights"}));
	EXPECT_EQ(titles(lib.search("景lights").tracks), (Names{"Tokyo夜景Lights"}));
	// Albums and people the same way.
	EXPECT_EQ(titles(lib.search("時間").albums), (Names{"大人の時間"}));
	EXPECT_EQ(names(lib.search("事変").people), (Names{"東京事変楽団"}));
	EXPECT_EQ(names(lib.search("丽君").people), (Names{"邓丽君乐队"}));
	EXPECT_TRUE(lib.search("時大").albums.empty());
	// And what was found by the beginnings of words before still is, and nothing more.
	EXPECT_EQ(titles(lib.search("bow sound").tracks), (Names{"Sound and Vision"}));
	EXPECT_TRUE(lib.search("ound").tracks.empty());
	EXPECT_TRUE(lib.search("eatles").albums.empty());
}

TEST(Text, SearchWords) {
	EXPECT_EQ(search_words("東京事変"), "東 京 事 変");
	EXPECT_EQ(search_words("tokyo夜景lights 2"), "tokyo 夜 景 lights 2");
	EXPECT_EQ(search_words("東 京"), "東 京");
	EXPECT_EQ(search_words(search_words("a東京b c")), search_words("a東京b c"));
	EXPECT_EQ(search_words("sigur ros"), "sigur ros");
	EXPECT_EQ(search_words("서울에서"), "서울에서");                  // Korean is written with spaces
	EXPECT_EQ(search_words(""), "");
	EXPECT_TRUE(has_unspaced_letters("abc日"));
	EXPECT_TRUE(has_unspaced_letters("ครับ"));
	EXPECT_FALSE(has_unspaced_letters("björk"));
	EXPECT_FALSE(has_unspaced_letters("서울"));
	EXPECT_TRUE(written_without_spaces(0x20B9F));                    // 𠮟, beyond the first plane
}

// An album of which some files carry MusicBrainz's id for it and the rest do not (a tagger's run
// that was not finished): one album. Until 2026-12-11 it was two, each with some of the tracks;
// two different ids in one folder stay two editions (the library's second pass of the audit of
// 2026-12-11).
TEST(Library, AnAlbumOfWhichOnlySomeFilesCarryItsMusicBrainzId) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	const auto with_id = [](Song song, const std::string& id, int64_t mtime = 5000) {
		FileRecord f = song.record();
		f.tracks[0].tags.mb_album_id = id;
		f.mtime = mtime;
		return f;
	};
	lib.store(root, "Ann/Songs/01 One.flac", with_id(Song{"One", "Ann", "Songs", 1, "Ann"}, "id-1"));
	lib.store(root, "Ann/Songs/02 Two.flac", with_id(Song{"Two", "Ann", "Songs", 2, "Ann"}, ""));
	lib.finish_changes();
	std::vector<AlbumRow> albums = lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].tracks, 2);
	// A file of another edition beside them: two albums, the one without an id with the first.
	lib.store(root, "Ann/Songs/03 Three.flac", with_id(Song{"Three", "Ann", "Songs", 3, "Ann"}, "id-2"));
	lib.finish_changes();
	albums = lib.albums();
	ASSERT_EQ(albums.size(), 2u);
	const auto tracks_of = [&](const std::string& title) {
		for (const AlbumRow& a : lib.albums())
			for (const TrackRow& t : lib.album_tracks(a.id))
				if (t.title == title) return titles(lib.album_tracks(a.id));
		return Names{};
	};
	// With two editions there, the file without an id belongs to neither by its tags: it stays
	// with the album it was in, as long as nothing says otherwise.
	EXPECT_EQ(tracks_of("Three"), (Names{"Three"}));
	// The file without an id read again: the same.
	lib.store(root, "Ann/Songs/02 Two.flac", with_id(Song{"Two", "Ann", "Songs", 2, "Ann"}, "", 6000));
	lib.finish_changes();
	EXPECT_EQ(lib.albums().size(), 2u);
	EXPECT_EQ(tracks_of("Three"), (Names{"Three"}));
}

// Files that name the album but not whose it is, beside files that do: one album.
TEST(Library, TracksWithoutAnAlbumArtistJoinTheAlbumBesideThem) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	// The file without the tag comes first, so the album has to be found for it afterwards.
	lib.store(root, "Band/Record/04 Four.flac", Song{"Four", "Band", "Record", 4}.record());
	lib.store(root, "Band/Record/01 One.flac", Song{"One", "Band", "Record", 1, "Band"}.record());
	lib.store(root, "Band/Record/02 Two.flac", Song{"Two", "Band feat. Guest", "Record", 2, "Band"}.record());
	FileRecord bare;                                               // and one without any tags, numbered like the others
	bare.size = 5;
	bare.mtime = 5;
	bare.tracks.emplace_back();
	bare.tracks[0].audio.format = "FLAC";
	bare.tracks[0].audio.seconds = 60;
	lib.store(root, "Band/Record/03 Three.flac", bare);
	lib.finish_changes();
	const std::vector<AlbumRow> albums = lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].artist, "Band");
	EXPECT_EQ(albums[0].tracks, 4);
	EXPECT_FALSE(albums[0].compilation);
	EXPECT_EQ(titles(lib.album_tracks(albums[0].id)), (Names{"One", "Two", "Three", "Four"}));
	const std::vector<PersonRow> artists = lib.people(Role::AlbumArtist);
	ASSERT_EQ(artists.size(), 1u);
	EXPECT_EQ(artists[0].name, "Band");
	EXPECT_EQ(artists[0].tracks, 4);
	// Stored again (the file was touched): still one album.
	lib.store(root, "Band/Record/04 Four.flac", Song{"Four!", "Band", "Record", 4}.record());
	lib.finish_changes();
	ASSERT_EQ(lib.albums().size(), 1u);
	EXPECT_EQ(lib.albums()[0].tracks, 4);

	// Two albums of one title in a folder, each saying whose it is: nothing to join, and a track
	// that does not say stays apart.
	lib.store(root, "Mix/a.flac", Song{"A", "First", "Greatest Hits", 1, "First"}.record());
	lib.store(root, "Mix/b.flac", Song{"B", "Second", "Greatest Hits", 1, "Second"}.record());
	lib.store(root, "Mix/c.flac", Song{"C", "Third", "Greatest Hits", 1}.record());
	lib.finish_changes();
	int hits = 0;
	for (const AlbumRow& a : lib.albums()) hits += a.title == "Greatest Hits";
	EXPECT_EQ(hits, 3);

	// An album none of whose tracks names any artist is by nobody we know, not by "various artists".
	lib.store(root, "1995 - Nameless/01 x.flac", bare);
	lib.store(root, "1995 - Nameless/02 y.flac", bare);
	lib.finish_changes();
	for (const AlbumRow& a : lib.albums())
		if (a.title == "Nameless") {
			EXPECT_EQ(a.artist, "");
			EXPECT_FALSE(a.compilation);
			EXPECT_EQ(a.tracks, 2);
			EXPECT_EQ(a.year, 1995);
		}
}

// Tagging a file anew keeps the track, and with it what the listener did with it.
TEST(Library, ATrackKeepsItsIdentity) {
	Shelf shelf;
	Library& lib = shelf.lib;
	const int64_t id = shelf.track_id("Breaking Glass");
	ASSERT_NE(id, 0);
	lib.set_rating(id, 9);
	shelf.clock = 2000000;
	lib.count_play(id);
	lib.count_play(id);
	lib.count_skip(id);

	// The same file, now with another title, artist and album.
	lib.store(shelf.root, "David Bowie/Low/02 Breaking Glass.flac", Song{"Breaking Glass (2017 Remaster)", "Bowie, David", "Low (Remaster)", 2, "Bowie, David"}.record());
	lib.finish_changes();
	TrackRow t;
	ASSERT_TRUE(lib.track(id, t));
	EXPECT_EQ(t.title, "Breaking Glass (2017 Remaster)");
	EXPECT_EQ(t.album, "Low (Remaster)");
	EXPECT_EQ(t.rating, 9);
	EXPECT_EQ(t.play_count, 2);
	EXPECT_EQ(t.skip_count, 1);
	EXPECT_EQ(t.last_played, 2000000);
	EXPECT_EQ(t.added, 1000000);
	EXPECT_EQ(lib.album_tracks(shelf.album_id("Low")).size(), 2u);
	EXPECT_EQ(lib.album_tracks(shelf.album_id("Low (Remaster)")).size(), 1u);
	EXPECT_EQ(titles(lib.search("remaster").tracks), (Names{"Breaking Glass (2017 Remaster)"}));
	EXPECT_TRUE(lib.search("glass").tracks.size() == 1);
	// The old words are gone with the old tags.
	bool has_new_name = false;
	for (const PersonRow& p : lib.people(Role::AlbumArtist)) has_new_name = has_new_name || p.name == "Bowie, David";
	EXPECT_TRUE(has_new_name);

	// Tagged back: the album that was made for it is gone again, and so is the name.
	lib.store(shelf.root, "David Bowie/Low/02 Breaking Glass.flac", Song{"Breaking Glass", "David Bowie", "Low", 2, "David Bowie"}.record());
	lib.finish_changes();
	EXPECT_EQ(shelf.album_id("Low (Remaster)"), 0);
	EXPECT_EQ(lib.album_tracks(shelf.album_id("Low")).size(), 3u);
	for (const PersonRow& p : lib.people(Role::AlbumArtist)) EXPECT_NE(p.name, "Bowie, David");
	lib.set_rating(id, 0);
	ASSERT_TRUE(lib.track(id, t));
	EXPECT_EQ(t.rating, 0);
	lib.set_rating(id, 99);
	ASSERT_TRUE(lib.track(id, t));
	EXPECT_EQ(t.rating, 10);
}

TEST(Library, MissingFilesAreKeptForAWhile) {
	Shelf shelf;
	Library& lib = shelf.lib;
	const auto known = lib.known_files(shelf.root);
	ASSERT_EQ(known.size(), 12u);
	const int64_t low = shelf.album_id("Low");
	const int64_t glass = shelf.track_id("Breaking Glass");
	lib.set_rating(glass, 8);
	for (const auto& [path, file] : known)
		if (path.rfind("David Bowie/Low/", 0) == 0) lib.mark_missing(file.id);
	lib.finish_changes();
	// Out of every list ...
	EXPECT_EQ(shelf.album_id("Low"), 0);
	EXPECT_TRUE(lib.search("glass").tracks.empty());
	EXPECT_TRUE(lib.album_tracks(low).empty());
	EXPECT_EQ(lib.summary().tracks, 9);
	EXPECT_EQ(lib.summary().missing_files, 3);
	EXPECT_EQ(lib.missing_files().size(), 3u);
	for (const PersonRow& p : lib.people(Role::AlbumArtist))
		if (p.name == "David Bowie") EXPECT_EQ(p.albums, 1);
	// ... but not forgotten: when the files are back, so is everything about them.
	shelf.clock += 86400;
	for (const auto& [path, file] : lib.known_files(shelf.root))
		if (file.missing) lib.mark_present(file.id);
	lib.finish_changes();
	EXPECT_EQ(shelf.album_id("Low"), low);
	TrackRow t;
	ASSERT_TRUE(lib.track(glass, t));
	EXPECT_EQ(t.rating, 8);
	EXPECT_EQ(lib.summary().tracks, 12);

	// Away for longer than the time allowed: dropped for good, with the album and names nobody else has.
	for (const auto& [path, file] : lib.known_files(shelf.root))
		if (path.rfind("loose/", 0) == 0) lib.mark_missing(file.id);
	shelf.clock += 31 * 86400;
	lib.finish_changes();
	EXPECT_EQ(lib.known_files(shelf.root).size(), 11u);
	EXPECT_TRUE(lib.missing_files().empty());
	for (const PersonRow& p : lib.people(Role::Artist)) EXPECT_NE(p.name, "Nina Simone");
	for (const GenreRow& g : lib.genres()) EXPECT_NE(g.name, "Jazz");
	EXPECT_TRUE(lib.search("sinnerman").tracks.empty());
}

TEST(Library, MovedFilesStayWhatTheyAre) {
	Shelf shelf;
	Library& lib = shelf.lib;
	const int64_t glass = shelf.track_id("Breaking Glass");
	lib.set_rating(glass, 7);
	const int64_t other = lib.add_root("/more");
	for (const auto& [path, file] : lib.known_files(shelf.root))
		if (path.rfind("David Bowie/Low/", 0) == 0) lib.move_file(file.id, other, "Bowie - Low (1977)/" + path.substr(path.rfind('/') + 1));
	lib.finish_changes();
	TrackRow t;
	ASSERT_TRUE(lib.track(glass, t));
	EXPECT_EQ(t.path, "/more/Bowie - Low (1977)/02 Breaking Glass.flac");
	EXPECT_EQ(t.rating, 7);
	// Still one album "Low" with its three tracks, now where the files are.
	int lows = 0;
	for (const AlbumRow& a : lib.albums())
		if (a.title == "Low") {
			++lows;
			EXPECT_EQ(a.tracks, 3);
		}
	EXPECT_EQ(lows, 1);
	EXPECT_EQ(lib.known_files(other).size(), 3u);
	EXPECT_EQ(lib.known_files(shelf.root).size(), 9u);

	// The same album a second time in another folder is another album.
	lib.store(shelf.root, "Bowie (MP3)/Low/01.mp3", Song{"Speed of Life", "David Bowie", "Low", 1, "David Bowie", 0, "1977", {"Rock"}, {}, 200, "MP3"}.record());
	lib.finish_changes();
	lows = 0;
	for (const AlbumRow& a : lib.albums()) lows += a.title == "Low";
	EXPECT_EQ(lows, 2);

	// A folder taken out of the library takes its files along, and albums left empty go.
	lib.remove_root(other);
	lows = 0;
	for (const AlbumRow& a : lib.albums()) lows += a.title == "Low";
	EXPECT_EQ(lows, 1);
	EXPECT_FALSE(lib.track(glass, t));
	EXPECT_EQ(lib.roots().size(), 1u);
}

// A disc image: one file, many tracks, and the same music in two forms.
TEST(Library, DiscImages) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	FileRecord disc;
	disc.size = 4000000000;
	disc.mtime = 1;
	for (int area = 0; area < 2; ++area)
		for (int i = 0; i < 3; ++i) {
			TrackRecord t;
			t.subtrack = i;
			t.area = area;
			t.alternate = area == 1;
			t.tags.title = i == 1 ? "" : "Part " + std::to_string(i + 1);
			t.tags.artists = {"Miles Davis"};
			t.tags.album = "Kind of Blue";
			t.tags.album_artists = {"Miles Davis"};
			t.tags.track = i + 1;
			t.tags.date = "1999-06-08";
			t.audio.format = "SACD";
			t.audio.rate = 2822400;
			t.audio.bits = 1;
			t.audio.channels = area == 1 ? 6 : 2;
			t.audio.lossless = true;
			t.audio.seconds = 300;
			disc.tracks.push_back(t);
		}
	lib.store(root, "Miles Davis - Kind of Blue.iso", disc);
	lib.finish_changes();
	const std::vector<AlbumRow> albums = lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].tracks, 3);                                // each piece of music once
	EXPECT_DOUBLE_EQ(albums[0].seconds, 900);
	EXPECT_EQ(albums[0].format, "DSD64");
	EXPECT_EQ(albums[0].channels, 6);                              // ... and the album says that there is a surround form
	const std::vector<TrackRow> stereo = lib.album_tracks(albums[0].id);
	EXPECT_EQ(titles(stereo), (Names{"Part 1", "Track 2", "Part 3"}));   // a track without a title gets a name
	EXPECT_EQ(stereo[2].ref().subtrack, 2);
	EXPECT_EQ(stereo[2].ref().area, TrackRef::Area::Stereo);
	const std::vector<TrackRow> both = lib.album_tracks(albums[0].id, true);
	ASSERT_EQ(both.size(), 6u);
	EXPECT_EQ(both[5].ref().area, TrackRef::Area::Multichannel);
	EXPECT_EQ(both[5].channels, 6);
	EXPECT_EQ(lib.summary().tracks, 3);
	EXPECT_EQ(lib.search("part").tracks.size(), 2u);

	// Read again with one track less (and nothing else changed): the others keep their identity.
	const int64_t first = stereo[0].id;
	disc.tracks.erase(disc.tracks.begin() + 2);
	disc.tracks.pop_back();
	lib.store(root, "Miles Davis - Kind of Blue.iso", disc);
	lib.finish_changes();
	EXPECT_EQ(lib.album_tracks(albums[0].id).size(), 2u);
	EXPECT_EQ(lib.album_tracks(albums[0].id)[0].id, first);
	EXPECT_EQ(lib.album_tracks(albums[0].id, true).size(), 4u);
}

// The files of a folder in the order of their numbers, whatever their tags say, as its folders are.
TEST(Library, AFoldersFilesWithNumbersAreInTheOrderOfThose) {
	Shelf shelf;
	Library& lib = shelf.lib;
	const auto put = [&](const std::string& path, const std::string& title) { lib.store(shelf.root, path, Song{title, "Nobody", "Numbers"}.record()); };
	put("Numbers/10 - Ten.flac", "Ten");
	put("Numbers/2 - Two.flac", "Two");
	put("Numbers/1 - One.flac", "One");
	put("Numbers/Disc 10/1.flac", "Last");
	put("Numbers/Disc 9/1.flac", "Before the last");
	lib.finish_changes();
	EXPECT_EQ(titles(lib.folder(shelf.root, "Numbers").tracks), (Names{"One", "Two", "Ten"}));
	EXPECT_EQ(titles(lib.tracks_under(shelf.root, "Numbers")), (Names{"One", "Two", "Ten", "Before the last", "Last"}));
}

TEST(Library, FoldersAndFilesThatCannotBeRead) {
	Shelf shelf;
	Library& lib = shelf.lib;
	FileRecord broken;
	broken.size = 10;
	broken.mtime = 1;
	broken.problem = "not a kind of file whose tags can be read, or damaged";
	lib.store(shelf.root, "loose/broken.flac", broken);
	lib.finish_changes();
	EXPECT_EQ(lib.summary().unreadable_files, 1);
	EXPECT_EQ(lib.summary().tracks, 12);
	EXPECT_EQ(lib.known_files(shelf.root).count("loose/broken.flac"), 1u);      // known, so it is not read again at every scan

	FolderListing top = lib.folder(shelf.root, "");
	EXPECT_EQ(top.folders, (Names{"The Beatles", "David Bowie", "loose", "Various"}));
	EXPECT_TRUE(top.tracks.empty());
	FolderListing bowie = lib.folder(shelf.root, "David Bowie");
	EXPECT_EQ(bowie.folders, (Names{"Heroes", "Low"}));
	FolderListing low = lib.folder(shelf.root, "David Bowie/Low");
	EXPECT_TRUE(low.folders.empty());
	EXPECT_EQ(titles(low.tracks), (Names{"Speed of Life", "Breaking Glass", "Sound and Vision"}));
	EXPECT_EQ(lib.folder(shelf.root, "The Beatles/The Beatles").folders, (Names{"CD1", "CD2"}));
	EXPECT_TRUE(lib.folder(shelf.root, "David").folders.empty());               // part of a name is not a folder
	EXPECT_TRUE(lib.folder(shelf.root, "no such").tracks.empty());

	// Everything in a folder and under it, in the order one sees walking through it.
	EXPECT_EQ(titles(lib.tracks_under(shelf.root, "David Bowie")), (Names{"Beauty and the Beast", "\"Heroes\"", "Speed of Life", "Breaking Glass", "Sound and Vision"}));
	EXPECT_EQ(titles(lib.tracks_under(shelf.root, "The Beatles")), (Names{"Back in the U.S.S.R.", "Dear Prudence", "Birthday"}));
	EXPECT_EQ(titles(lib.tracks_under(shelf.root, "David Bowie/Low")), (Names{"Speed of Life", "Breaking Glass", "Sound and Vision"}));
	EXPECT_TRUE(lib.tracks_under(shelf.root, "David").empty());
	const std::vector<TrackRow> all = lib.tracks_under(shelf.root, "");
	ASSERT_EQ(all.size(), 12u);
	EXPECT_EQ(all.front().title, "Back in the U.S.S.R.");                        // "The Beatles" comes first, as in the list of folders
	EXPECT_EQ(all.back().title, "Wave");
}

TEST(Library, IsKeptInAFile) {
	const std::string path = (test_files::temp_dir() / "library-test.db").generic_string();
	std::filesystem::remove(path);
	int64_t id = 0;
	{
		Library lib(path);
		const int64_t root = lib.add_root("/music/");
		EXPECT_EQ(lib.add_root("/music"), root);                   // the same folder is not added twice
		lib.store(root, "a/one.flac", Song{"One", "Somebody", "First", 1}.record());
		lib.finish_changes();
		lib.scanned(root);
		id = lib.search("one").tracks.at(0).id;
		lib.set_rating(id, 6);
	}
	{
		Library lib(path);
		ASSERT_EQ(lib.roots().size(), 1u);
		EXPECT_EQ(lib.roots()[0].path, "/music");
		EXPECT_GT(lib.roots()[0].last_scan, 0);
		TrackRow t;
		ASSERT_TRUE(lib.track(id, t));
		EXPECT_EQ(t.title, "One");
		EXPECT_EQ(t.rating, 6);
		EXPECT_EQ(lib.albums().size(), 1u);
	}
	// A library file from a later version is not touched.
	{
		Db raw(path);
		raw.exec("PRAGMA user_version = 999");
	}
	EXPECT_THROW(Library{path}, DbError);
	EXPECT_THROW(Library{"/no/such/folder/library.db"}, DbError);
}

// Classical music by work: a composer's works, each with its recordings (the tracks of one album
// that are part of it, in the order of their movements), and what names no work at the end.
// The composers of classical music: a track that names its work, or of a classical genre in
// any language; the writers of songs are left to "every composer".
TEST(Library, TheComposersOfClassicalMusic) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	const auto put = [&](const std::string& path, Song song) { lib.store(root, path, song.record()); };
	Song s{"Prelude", "A Lutenist", "Suites", 1, "A Lutenist", 0, "1990", {"Lute"}, {"Silvius Leopold Weiss"}, 200};
	s.work = "Suite in D minor";                                                   // a work, whatever the genre
	put("Weiss/01.flac", s);
	put("Hrv/01.flac", Song{"Pjesma", "Zbor", "Zborovi", 1, "Zbor", 0, "1990", {"Klasična glazba"}, {"Jakov Gotovac"}, 200});
	put("Opera/01.flac", Song{"Aria", "A Singer", "Arias", 1, "A Singer", 0, "1990", {"Opera"}, {"Giuseppe Verdi"}, 200});
	put("Pop/01.flac", Song{"A Forest", "The Cure", "Seventeen Seconds", 1, "The Cure", 0, "1980", {"Rock"}, {"Robert Smith"}, 200});
	put("Classic/01.flac", Song{"Song", "Band", "Hits", 1, "Band", 0, "1975", {"Classic Rock"}, {"A Songwriter"}, 200});
	put("RockOpera/01.flac", Song{"Overture", "Band", "Tommy", 1, "Band", 0, "1969", {"Rock Opera"}, {"Another Writer"}, 200});
	// One who wrote both: listed, with all their tracks counted.
	put("Both/01.flac", Song{"Sonata", "A Pianist", "Sonatas", 1, "A Pianist", 0, "1990", {"Classical"}, {"Both Ways"}, 200});
	put("Both/02.flac", Song{"Tune", "A Band", "Tunes", 1, "A Band", 0, "1990", {"Pop"}, {"Both Ways"}, 200});
	lib.finish_changes();
	Names classical, every;
	for (const PersonRow& p : lib.classical_composers()) classical.push_back(p.name + " " + std::to_string(p.tracks));
	for (const PersonRow& p : lib.people(Role::Composer)) every.push_back(p.name);
	EXPECT_EQ(classical, (Names{"Both Ways 2", "Giuseppe Verdi 1", "Jakov Gotovac 1", "Silvius Leopold Weiss 1"}));
	EXPECT_EQ(every.size(), 7u);
	EXPECT_FALSE(classical_genre_key("classic rock"));
	EXPECT_FALSE(classical_genre_key("symphonic metal"));
	EXPECT_TRUE(classical_genre_key("klassik"));
	EXPECT_TRUE(classical_genre_key("contemporary classical"));
}

TEST(Library, AComposersWorksAndTheirRecordings) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	const auto put = [&](const std::string& path, Song song) { lib.store(root, path, song.record()); };
	const Names beethoven = {"Ludwig van Beethoven"};
	// Two recordings of the Ninth, one of the Fifth, one of the Tenth (made up, for the order of
	// the numbers), and a piece that names no work. One album has its movements out of order on
	// the disc; the other names its album artist as the composer, as classical tags often do.
	Song s{"Allegro ma non troppo", "Wiener Philharmoniker", "Ninth (Vienna)", 1, "Wiener Philharmoniker", 0, "1980", {"Classical"}, beethoven, 900};
	s.work = "Symphony No. 9 in D minor, Op. 125";
	s.movement_number = 1;
	put("Vienna/01.flac", s);
	s.title = "Molto vivace";
	s.track = 2;
	s.movement_number = 2;
	put("Vienna/02.flac", s);
	s = Song{"Presto", "", "Ninth (Berlin)", 2, "Ludwig van Beethoven", 0, "1963", {"Classical"}, beethoven, 1500};
	s.work = "SYMPHONY NO. 9 IN D MINOR, OP. 125";       // the same work, otherwise written
	s.movement_number = 4;
	put("Berlin/02.flac", s);
	s.title = "Allegro";
	s.track = 1;
	s.movement_number = 1;
	put("Berlin/01.flac", s);
	s = Song{"Allegro con brio", "Chicago Symphony", "Fifth", 1, "Chicago Symphony", 0, "1975", {"Classical"}, beethoven, 450};
	s.work = "Symphony No. 5 in C minor, Op. 67";
	put("Chicago/01.flac", s);
	s = Song{"Sketch", "Somebody", "Tenth", 1, "Somebody", 0, "2001", {"Classical"}, beethoven, 300};
	s.work = "Symphony No. 10";
	put("Tenth/01.flac", s);
	put("Bagatelles/01.flac", Song{"Für Elise", "A Pianist", "Bagatelles", 1, "A Pianist", 0, "1990", {"Classical"}, beethoven, 180});
	put("Other/01.flac", Song{"Song", "Band", "Rock", 1, "Band", 0, "1990", {"Rock"}, {"Somebody Else"}, 180});
	lib.finish_changes();
	int64_t composer = 0;
	for (const PersonRow& p : lib.people(Role::Composer))
		if (p.name == "Ludwig van Beethoven") composer = p.id;
	ASSERT_NE(composer, 0);

	const std::vector<WorkRow> works = lib.works_of(composer);
	Names named;
	for (const WorkRow& w : works) named.push_back(w.title);
	EXPECT_EQ(named, (Names{"Symphony No. 5 in C minor, Op. 67", "Symphony No. 9 in D minor, Op. 125", "Symphony No. 10", ""}));
	const WorkRow& ninth = works[1];
	ASSERT_EQ(ninth.recordings.size(), 2u);
	// By year: Berlin (1963) before Vienna (1980). Berlin's album artist is the composer, so
	// whoever plays it is not known; its movements come in their order, not the disc's.
	EXPECT_EQ(ninth.recordings[0].album_title, "Ninth (Berlin)");
	EXPECT_EQ(ninth.recordings[0].year, 1963);
	EXPECT_EQ(ninth.recordings[0].performers, "");
	ASSERT_EQ(ninth.recordings[0].tracks.size(), 2u);
	TrackRow first, second;
	ASSERT_TRUE(lib.track(ninth.recordings[0].tracks[0], first));
	ASSERT_TRUE(lib.track(ninth.recordings[0].tracks[1], second));
	EXPECT_EQ(first.title, "Allegro");
	EXPECT_EQ(second.title, "Presto");
	EXPECT_EQ(ninth.recordings[0].seconds, 3000);
	EXPECT_EQ(ninth.recordings[1].album_title, "Ninth (Vienna)");
	EXPECT_EQ(ninth.recordings[1].performers, "Wiener Philharmoniker");
	EXPECT_EQ(ninth.recordings[1].tracks.size(), 2u);
	// What names no work: by album, at the end.
	ASSERT_EQ(works.back().recordings.size(), 1u);
	EXPECT_EQ(works.back().recordings[0].album_title, "Bagatelles");
	EXPECT_EQ(works.back().recordings[0].performers, "A Pianist");
	EXPECT_TRUE(lib.works_of(0).empty());
}

// A profile backed up and restored as the window does it, with no other program needed (the first
// version ran a Python script, which most Windows computers do not have): what belongs to no one
// computer goes, what is wrong is refused, and nothing is left half made.
TEST(Backup, AProfileGoesAndComesBackAndWhatIsWrongIsRefused) {
	namespace fs = std::filesystem;
	const fs::path root = test_files::temp_dir() / "backup \xc3\xbc";
	fs::remove_all(root);
	const fs::path home = root / "home";
	const auto put = [](const fs::path& path, const std::string& text) {
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << text;
	};
	const auto text_of = [](const fs::path& path) {
		std::ifstream in(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	fs::create_directories(home);
	{
		Library lib((home / "library.db").generic_string());
		lib.add_root((root / "music").generic_string());
		lib.post_later("lastfm", 1, "private");
		lib.post_later("listenbrainz", 2, "private");
	}
	put(home / "lyrics/one.lrc", "[00:01.00]words");
	put(home / "equalisers/Headphones.txt", "Preamp: -3 dB");
	put(home / "endpoints", "a key");
	const fs::path state = root / "session.json";
	put(state, R"({"version": 1, "volumeDb": -6, "output": {"kind": "direct", "dop": true},
	               "presets": [{"name": "Night", "settings": {"crossfeed": 2}}],
	               "settings": {"theme": "light", "compactRows": true, "artTint": true, "settingsExplanations": true, "albumsView": {"sort": "year"},
	                            "window": {"width": 900}, "listenbrainzToken": "secret", "lastfmSession": "secret2", "lastfmUser": "secret3", "remotePhones": ["key"]}})");
	put(fs::path(state).concat(".queue"), R"([{"path": "/music/a.flac", "title": "A"}])");

	const BackupSummary saved = back_up_profile(home / "library.db", state, root / "saved");
	EXPECT_EQ(saved.queue, 1);
	EXPECT_EQ(saved.assets, 2);
	EXPECT_EQ(saved.folders, std::vector<std::string>{(root / "music").generic_string()});
	const std::string session = text_of(root / "saved/session.json");
	EXPECT_NE(session.find("Night"), std::string::npos);
	EXPECT_EQ(session.find("secret"), std::string::npos);
	EXPECT_EQ(session.find("dop"), std::string::npos);
	EXPECT_EQ(session.find("remotePhones"), std::string::npos);
	EXPECT_EQ(session.find("window"), std::string::npos);
	// Settings added after the first list (they were dropped until 2026-12-17).
	for (const char* kept : {"\"compactRows\"", "\"artTint\"", "\"settingsExplanations\"", "\"albumsView\"", "\"year\""})
		EXPECT_NE(session.find(kept), std::string::npos) << kept;
	EXPECT_FALSE(fs::exists(root / "saved/endpoints"));
	EXPECT_EQ(inspect_backup(root / "saved").json(), saved.json());
	// The same by names that begin where one is. (The backup's library was looked for at the top of the disk.)
	{
		const fs::path here = fs::current_path();
		fs::current_path(root);
		std::string why;
		try {
			EXPECT_EQ(inspect_backup("saved").json(), saved.json());
			EXPECT_EQ(inspect_backup("./home/../saved/").json(), saved.json());
			EXPECT_EQ(back_up_profile("./home/library.db", "session.json", "saved too").json(), saved.json());
			EXPECT_EQ(text_of("saved too/backup.json"), text_of("saved/backup.json"));
			EXPECT_EQ(restore_backup("saved too", "restored too").json(), saved.json());
		} catch (const std::exception& e) {
			why = e.what();
		}
		fs::current_path(here);
		EXPECT_EQ(why, "");
	}

	// Nothing is written over, nor into the backup itself.
	EXPECT_THROW(back_up_profile(home / "library.db", state, root / "saved"), BackupError);
	EXPECT_THROW(restore_backup(root / "saved", home), BackupError);
	EXPECT_THROW(restore_backup(root / "saved", root / "saved/lyrics/inside"), BackupError);

	const BackupSummary restored = restore_backup(root / "saved", root / "restored");
	EXPECT_EQ(restored.json(), saved.json());
	EXPECT_NE(text_of(root / "restored/session.json").find("\"artTint\""), std::string::npos);
	EXPECT_EQ(text_of(root / "restored/lyrics/one.lrc"), "[00:01.00]words");
	EXPECT_EQ(text_of(root / "restored/session.json.queue"), text_of(fs::path(state).concat(".queue")));
	{
		Library again((root / "restored/library.db").generic_string());
		EXPECT_EQ(again.roots().size(), 1u);
		Library original((home / "library.db").generic_string());
		for (const char* service : {"lastfm", "listenbrainz"}) {
			EXPECT_EQ(original.waiting(service), 1);
			EXPECT_EQ(again.waiting(service), 0);
		}
	}

	// A backup changed since is refused before anything is made.
	put(root / "saved/lyrics/one.lrc", "changed");
	EXPECT_THROW(inspect_backup(root / "saved"), BackupError);
	EXPECT_THROW(restore_backup(root / "saved", root / "second"), BackupError);
	EXPECT_FALSE(fs::exists(root / "second"));
	// A state file cut short is refused as well.
	put(state, "{");
	EXPECT_THROW(back_up_profile(home / "library.db", state, root / "third"), BackupError);
	EXPECT_FALSE(fs::exists(root / "third"));
	for (const fs::directory_entry& entry : fs::directory_iterator(root))
		EXPECT_NE(entry.path().filename().string().rfind(".arietta-", 0), 0u) << entry.path();
	fs::remove_all(root);
}

// The words a track is found by are written at the end of a change, for all of it at once.
TEST(Library, TheSearchFollowsEveryChange) {
	const fs::path dir = test_files::temp_dir() / "search-follows";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const std::string file = (dir / "library.db").generic_string();
	Library lib(file);
	const int64_t root = lib.add_root("/music");
	const auto found = [&](const std::string& words) { return titles(lib.search(words).tracks); };
	const auto song = [](const std::string& title) { return Song{title, "Ann", "First", 1, "Ann"}.record(); };
	lib.store(root, "Ann/First/01.flac", song("Tidewater"));
	EXPECT_EQ(found("tidewater"), Names{"Tidewater"});
	// Read twice within one change: the last word counts, and is there once.
	{
		Library::Together change(lib);
		lib.store(root, "Ann/First/01.flac", song("Harbour"));
		lib.store(root, "Ann/First/01.flac", song("Lantern"));
		lib.store(root, "Ann/First/02.flac", song("Glasshouse"));
		change.done();
	}
	EXPECT_TRUE(found("tidewater").empty());
	EXPECT_TRUE(found("harbour").empty());
	EXPECT_EQ(found("lantern"), Names{"Lantern"});
	EXPECT_EQ(found("glasshouse"), Names{"Glasshouse"});
	// A change undone leaves none of its words, neither now nor with the next change.
	{
		Library::Together change(lib);
		lib.store(root, "Ann/First/01.flac", song("Undone"));
	}
	EXPECT_TRUE(found("undone").empty());
	lib.store(root, "Ann/First/03.flac", song("Ferry"));
	EXPECT_TRUE(found("undone").empty());
	EXPECT_EQ(found("lantern"), Names{"Lantern"});
	// Stored and gone again within one change: no words are left behind for a track that is not there.
	{
		Library::Together change(lib);
		lib.store(root, "Ann/First/04.flac", song("Passing"));
		lib.remove_root(root);
		change.done();
	}
	Db look(file, Db::Opening::ReadOnly);
	Statement left = look.prepare("SELECT COUNT(*) FROM track_search");
	ASSERT_TRUE(left.step());
	EXPECT_EQ(left.integer(0), 0);
}

// A statement let go of is kept by its connection and used again, as if it were new.
TEST(Db, StatementsAreKeptAndUsedAgain) {
	const fs::path dir = test_files::temp_dir() / "statements-kept";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const std::string file = (dir / "a.db").generic_string();
	Statement outlives;
	{
		Db db(file);
		db.exec("PRAGMA journal_mode = WAL; CREATE TABLE n (v INTEGER, w TEXT)");
		const char* const add = "INSERT INTO n (v, w) VALUES (?, ?)";
		db.prepare(add).bind(1, 1).bind(2, "one").run();
		db.prepare(add).bind(1, 2).run();                       // nothing of the values before is left in it
		const char* const all = "SELECT v, w FROM n ORDER BY v";
		{
			Statement half = db.prepare(all);
			ASSERT_TRUE(half.step());
			// The same text while the first is in use: one of its own, from the beginning.
			Statement other = db.prepare(all);
			ASSERT_TRUE(other.step());
			EXPECT_EQ(other.integer(0), 1);
			ASSERT_TRUE(other.step());
			EXPECT_EQ(other.integer(0), 2);
			EXPECT_TRUE(other.is_null(1));
			ASSERT_TRUE(half.step());
			EXPECT_EQ(half.integer(0), 2);
		}                                                        // let go of in the middle of its rows
		// Kept ones hold nothing open: another connection may empty the log, and tables may change.
		Db second(file);
		Statement log = second.prepare("PRAGMA wal_checkpoint(TRUNCATE)");
		ASSERT_TRUE(log.step());
		EXPECT_EQ(log.integer(0), 0) << "a kept statement holds the database open";
		log.reset();
		second.exec("ALTER TABLE n ADD COLUMN x INTEGER DEFAULT 7");
		Statement again = db.prepare(all);
		ASSERT_TRUE(again.step());
		EXPECT_EQ(again.text(1), "one");
		again.reset();
		// Many different ones, more than are kept.
		for (int i = 0; i < 400; ++i) {
			Statement s = db.prepare("SELECT " + std::to_string(i) + " + x FROM n LIMIT 1");
			ASSERT_TRUE(s.step());
			EXPECT_EQ(s.integer(0), i + 7);
		}
		EXPECT_THROW(db.prepare("SELECT nothing FROM nowhere"), DbError);
		outlives = db.prepare(all);
	}
}
