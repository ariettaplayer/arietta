// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Reading artist, album, year, track number and title from the names of folders and files, in
// the forms collectors give them.
#include <gtest/gtest.h>

#include <string>

#include "library/guess.h"
#include "library/library.h"

using namespace arietta;

namespace {

// The guess as one line: artist | album | date | disc.track | title
std::string guess(const std::string& path, bool file_is_album = false) {
	const PathGuess g = guess_from_path(path, file_is_album);
	return g.artist + " | " + g.album + " | " + g.date + " | " + std::to_string(g.disc) + "." + std::to_string(g.track) + " | " + g.title;
}

}  // namespace

TEST(Guess, FoldersAsCollectorsNameThem) {
	EXPECT_EQ(guess("Paper Lanterns - Quiet Harbour (1967) [2016 ABCD XYSACD 2175] {DSD64}/01 - She Has Funny Hats.dff"),
	          "Paper Lanterns | Quiet Harbour | 1967 | 0.1 | She Has Funny Hats");
	EXPECT_EQ(guess("Mokri 3p - Mokri 3P (2003)/01 - Mokri 3p - Marija.mp3"), "Mokri 3p | Mokri 3P | 2003 | 0.1 | Marija");
	EXPECT_EQ(guess("[SACD] The Why - Why's Next (1971)(2010 SHM-SACD)/01 - Baba O'Malley.flac"), "The Why | Why's Next | 1971 | 0.1 | Baba O'Malley");
	EXPECT_EQ(guess("1995 - Fable (FLAC)/12. Settle My Soul.flac"), " | Fable | 1995 | 0.12 | Settle My Soul");
	// A long dash, and round brackets that belong to the album's name.
	EXPECT_EQ(guess("Home/album/Tom Barley & The Sailors \xE2\x80\x93 Fable (The Best Of Tom Barley And The Sailors)/01 Is This Home.flac"),
	          "Tom Barley & The Sailors | Fable (The Best Of Tom Barley And The Sailors) |  | 0.1 | Is This Home");
	EXPECT_EQ(guess("1972. Salt And Pepper - Greatest Hits (XYZ, CDXYZ 69003, Austria)/Salt & Pepper - Greatest Hits.flac"),
	          "Salt And Pepper | Greatest Hits | 1972 | 0.0 | Salt & Pepper - Greatest Hits");
	// A set of discs in folders of their own.
	EXPECT_EQ(guess("The Floors - 1971 - L.A. Morning (50th Anniversary - X2 1234567, 123456789012) - FLAC/CD2 - Sessions Part 1/03 - Riders on the Tram.flac"),
	          "The Floors | L.A. Morning | 1971 | 2.3 | Riders on the Tram");
	EXPECT_EQ(guess("Artist - Album/Disc 2 of 3/2-07 Title.flac"), "Artist | Album |  | 2.7 | Title");
	EXPECT_EQ(guess("Artist - Album (Disc 3)/07 Title.flac"), "Artist | Album |  | 3.7 | Title");
	EXPECT_EQ(guess("Unknown Artist - Some Rip/03 Track.flac"), " | Some Rip |  | 0.3 | Track");
	// The artist's folder above says nothing we take; the album's own folder does.
	EXPECT_EQ(guess("Glass Harbour/1990 - Northern Lights (ABCD7 2006 SACD Remaster)/01 - Lights in My Eyes.flac"), " | Northern Lights | 1990 | 0.1 | Lights in My Eyes");
	EXPECT_EQ(guess("Some Band/Some Album/03 Song.flac"), " | Some Album |  | 0.3 | Song");
	EXPECT_EQ(guess("Artist - Album - Deluxe Edition (2011) [24-96]/1. One.flac"), "Artist | Album - Deluxe Edition | 2011 | 0.1 | One");
}

// Names shops and rippers give untagged files, and a year in brackets in front.
TEST(Guess, NamesOfShopsAndRippers) {
	EXPECT_EQ(guess("Band - Album/Band - Album - 01 Title.wav"), "Band | Album |  | 0.1 | Title");
	EXPECT_EQ(guess("Band - Album - Live/Band - Album - Live - 12 One - Two.wav"), "Band | Album - Live |  | 0.12 | One - Two");
	EXPECT_EQ(guess("Band - Album/Band - Another - 01 Title.wav"), "Band | Album |  | 0.0 | Another - 01 Title");
	EXPECT_EQ(guess("Band - Album/1.01 Title.flac"), "Band | Album |  | 1.1 | Title");
	EXPECT_EQ(guess("Band - Album/1-2 Title.flac"), "Band | Album |  | 1.2 | Title");
	EXPECT_EQ(guess("Band - Album/10.15 Saturday Night.flac"), "Band | Album |  | 0.10 | 15 Saturday Night");      // as before
	EXPECT_EQ(guess("[1997] The Album/01 One.flac"), " | The Album | 1997 | 0.1 | One");
	EXPECT_EQ(guess("(1997) The Album/01 One.flac"), " | The Album | 1997 | 0.1 | One");
	EXPECT_EQ(guess("(1997) Band - The Album/01 One.flac"), "Band | The Album | 1997 | 0.1 | One");
	EXPECT_EQ(guess("[SACD] The Album/01 One.flac"), " | The Album |  | 0.1 | One");
}

TEST(Guess, FileNames) {
	// A number is the track's if it is written as one or set off; otherwise it is the title's.
	EXPECT_EQ(guess("Nena - Nena (1983)/99 Luftballons.flac"), "Nena | Nena | 1983 | 0.0 | 99 Luftballons");
	EXPECT_EQ(guess("Band - Album/7 Seconds.flac"), "Band | Album |  | 0.0 | 7 Seconds");
	EXPECT_EQ(guess("Band - Album/07 Seconds.flac"), "Band | Album |  | 0.7 | Seconds");
	EXPECT_EQ(guess("Band - Album/7. Seconds.flac"), "Band | Album |  | 0.7 | Seconds");
	EXPECT_EQ(guess("Band - Album/7 - Seconds.flac"), "Band | Album |  | 0.7 | Seconds");
	EXPECT_EQ(guess("Band - Album/01_some_title.flac"), "Band | Album |  | 0.1 | some title");
	EXPECT_EQ(guess("Band - Album/2-03 Title.flac"), "Band | Album |  | 2.3 | Title");
	EXPECT_EQ(guess("Band - Album/11-02 Title.flac"), "Band | Album |  | 11.2 | Title");
	EXPECT_EQ(guess("Band - Album/01-05 - Title.flac"), "Band | Album |  | 1.5 | Title");
	EXPECT_EQ(guess("Band - Album/1-103.flac"), "Band | Album |  | 0.1 | 103");
	EXPECT_EQ(guess("Band - Album/2011-02 Title.flac"), "Band | Album |  | 0.0 | 2011-02 Title");
	EXPECT_EQ(guess("Band - Album/100.flac"), "Band | Album |  | 0.0 | 100");
	EXPECT_EQ(guess("Band - Album/1999.flac"), "Band | Album |  | 0.0 | 1999");
	// A dash in a title is a dash in a title, unless what stands before it is the folder's artist.
	EXPECT_EQ(guess("Band - Album/05 - Song - Live.flac"), "Band | Album |  | 0.5 | Song - Live");
	EXPECT_EQ(guess("Band - Album/05 - BAND - Song - Live.flac"), "Band | Album |  | 0.5 | Song - Live");
	// Without a folder that tells: "Artist - Title".
	EXPECT_EQ(guess("Somebody - Some Song.mp3"), "Somebody |  |  | 0.0 | Some Song");
	EXPECT_EQ(guess("07 - Somebody - Some Song.mp3"), "Somebody |  |  | 0.7 | Some Song");
	EXPECT_EQ(guess("just a name.mp3"), " |  |  | 0.0 | just a name");
}

TEST(Guess, FoldersThatAreNoAlbums) {
	// Places where all sorts of things lie do not become albums, numbered files or not.
	EXPECT_EQ(guess("download/01 - Song.mp3"), " |  |  | 0.1 | Song");
	EXPECT_EQ(guess("Music/Somebody - Some Song.mp3"), "Somebody |  |  | 0.0 | Some Song");
	EXPECT_EQ(guess("New folder/03 x.flac"), " |  |  | 0.3 | x");
	// A folder with any name and files without numbers: not enough to call it an album.
	EXPECT_EQ(guess("Favourites/Some Song.mp3"), " |  |  | 0.0 | Some Song");
	// ... with numbered files it is one.
	EXPECT_EQ(guess("Favourites/02 Some Song.mp3"), " | Favourites |  | 0.2 | Some Song");
}

TEST(Guess, DiscImages) {
	// The image's own name stands where a folder's would; titles are the disc's business.
	EXPECT_EQ(guess("Maker Highend - Test Demo Disc_iso/Maker High End - Test Demo Disc.iso", true), "Maker High End | Test Demo Disc |  | 0.0 | ");
	EXPECT_EQ(guess("x/Some Artist - Some Album (1999) [SACD].iso", true), "Some Artist | Some Album | 1999 | 0.0 | ");
	EXPECT_EQ(guess("Just An Album.iso", true), " | Just An Album |  | 0.0 | ");
}

TEST(Guess, OnlyWhatTheTagsLack) {
	Tags tags;
	EXPECT_EQ(fill_from_path("The Band - The Album (1970)/03 - The Song.flac", false, tags), GuessedTitle | GuessedArtist | GuessedAlbum | GuessedDate | GuessedTrack);
	EXPECT_EQ(tags.title, "The Song");
	EXPECT_EQ(tags.artists, (std::vector<std::string>{"The Band"}));
	EXPECT_EQ(tags.album, "The Album");
	EXPECT_EQ(tags.album_artists, (std::vector<std::string>{"The Band"}));
	EXPECT_EQ(tags.date, "1970");
	EXPECT_EQ(tags.track, 3);

	// A file that knows its title and artist but not its album (as DSD files often do).
	Tags some;
	some.title = "Purple Maze";
	some.artists = {"Jim Hendricks"};
	EXPECT_EQ(fill_from_path("The Jim Hendricks Experiment - Are You Expected (1967) {DSD64}/01 - Purple Maze.dff", false, some), GuessedAlbum | GuessedDate | GuessedTrack);
	EXPECT_EQ(some.title, "Purple Maze");
	EXPECT_EQ(some.artists, (std::vector<std::string>{"Jim Hendricks"}));
	EXPECT_EQ(some.album, "Are You Expected");
	EXPECT_EQ(some.album_artists, (std::vector<std::string>{"The Jim Hendricks Experiment"}));

	// A file with all its tags: nothing is touched, whatever the folder is called.
	Tags full;
	full.title = "T";
	full.artists = {"A"};
	full.album = "B";
	full.date = "2001";
	full.track = 9;
	EXPECT_EQ(fill_from_path("Other Artist - Other Album (1999)/01 - Other Title.flac", false, full), 0);
	EXPECT_EQ(full.title, "T");
	EXPECT_EQ(full.album, "B");
	EXPECT_TRUE(full.album_artists.empty());
	EXPECT_EQ(full.date, "2001");
	EXPECT_EQ(full.track, 9);
}

// A folder of a compilation without tags: each file names its own artist, and they are one album
// of various artists. The artist of a file's name used to be the album's artist too: an album for
// each artist, all under the folder's name (found in a real collection, 48 of them out of one folder).
TEST(Guess, ACompilationWithoutTagsIsOneAlbum) {
	Tags one;
	fill_from_path("Best Songs Ever/006 - First Band - A Song.mp3", false, one);
	EXPECT_EQ(one.artists, (std::vector<std::string>{"First Band"}));
	EXPECT_EQ(one.album, "Best Songs Ever");
	EXPECT_TRUE(one.album_artists.empty());
	EXPECT_EQ(one.track, 6);

	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	// One file of it has tags that say "Various Artists" (it was tagged, the others were not): the
	// same album, whichever comes first.
	{
		FileRecord f;
		f.size = 100;
		f.mtime = 1;
		TrackRecord t;
		t.audio.format = "MP3";
		t.audio.rate = 44100;
		t.audio.channels = 2;
		t.audio.seconds = 200;
		t.tags.title = "The Tagged One";
		t.tags.artists = {"Fourth Act"};
		t.tags.album = "Best Songs Ever";
		t.tags.album_artists = {"Various Artists"};
		t.tags.track = 4;
		f.tracks.push_back(t);
		lib.store(root, "Best Songs Ever/004 - Fourth Act - The Tagged One.mp3", f);
	}
	const char* const names[] = {"001 - First Band - A Song.mp3", "002 - Second Singer - Another Song.mp3", "003 - Third Group - Yet Another.mp3"};
	for (const char* name : names) {
		FileRecord f;
		f.size = 100;
		f.mtime = 1;
		TrackRecord t;
		t.audio.format = "MP3";
		t.audio.rate = 44100;
		t.audio.channels = 2;
		t.audio.seconds = 200;
		f.tracks.push_back(t);
		lib.store(root, std::string("Best Songs Ever/") + name, f);
	}
	lib.finish_changes();
	const std::vector<AlbumRow> albums = lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].title, "Best Songs Ever");
	EXPECT_EQ(albums[0].artist, "Various Artists");
	EXPECT_TRUE(albums[0].compilation);
	EXPECT_EQ(albums[0].tracks, 4);
	const std::vector<TrackRow> tracks = lib.album_tracks(albums[0].id);
	ASSERT_EQ(tracks.size(), 4u);
	EXPECT_EQ(tracks[1].artist, "Second Singer");
	EXPECT_EQ(tracks[3].title, "The Tagged One");
	EXPECT_EQ(tracks[1].title, "Another Song");
	EXPECT_EQ(tracks[1].track, 2);
}

// In the library: files without tags come out as an album, and are marked as guessed.
TEST(Guess, UntaggedFilesInTheLibrary) {
	Library lib(":memory:");
	const int64_t root = lib.add_root("/music");
	for (int i = 1; i <= 3; ++i) {
		FileRecord f;
		f.size = 100 + i;
		f.mtime = 1;
		TrackRecord t;
		t.audio.format = "DSDIFF";
		t.audio.rate = 2822400;
		t.audio.bits = 1;
		t.audio.channels = 2;
		t.audio.lossless = true;
		t.audio.seconds = 100;
		f.tracks.push_back(t);
		lib.store(root, "Paper Lanterns - Quiet Harbour (1967) {DSD64}/0" + std::to_string(i) + " - Song " + std::to_string(i) + ".dff", f);
	}
	lib.finish_changes();
	const std::vector<AlbumRow> albums = lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].title, "Quiet Harbour");
	EXPECT_EQ(albums[0].artist, "Paper Lanterns");
	EXPECT_EQ(albums[0].year, 1967);
	EXPECT_EQ(albums[0].tracks, 3);
	const std::vector<TrackRow> tracks = lib.album_tracks(albums[0].id);
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[1].title, "Song 2");
	EXPECT_EQ(tracks[1].track, 2);
	EXPECT_EQ(tracks[1].artist, "Paper Lanterns");
	EXPECT_EQ(tracks[1].guessed, GuessedTitle | GuessedArtist | GuessedAlbum | GuessedDate | GuessedTrack);
	EXPECT_EQ(lib.people(Role::AlbumArtist).at(0).name, "Paper Lanterns");
	EXPECT_EQ(lib.search("paper harb song").tracks.size(), 3u);
}
