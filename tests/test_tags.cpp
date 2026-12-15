// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The tag reader against files whose tags were written byte by byte (tag_test_files.h).
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "library/tags.h"
#include "tag_test_files.h"

using namespace arietta;
using test_files::Bytes;
using Names = std::vector<std::string>;

namespace {

Tags read(const std::string& name, const Bytes& file, FileAudio* audio = nullptr, std::vector<Picture>* pictures = nullptr) {
	Tags t;
	std::string error;
	EXPECT_TRUE(read_tags(test_files::write_file(name, file), t, audio, pictures, &error)) << error;
	return t;
}

std::string other(const Tags& t, const std::string& key) {
	for (const auto& [k, v] : t.other)
		if (k == key) return v;
	return {};
}

}  // namespace

// What a careful tagger writes into a FLAC file: every value where it belongs, several values as
// several entries.
TEST(Tags, FlacAsACarefulTaggerWritesIt) {
	FileAudio audio;
	const Tags t = read("careful.flac", test_files::flac_tagged({
		{"TITLE", "Under Pressure"}, {"TITLESORT", "Under Pressure"},
		{"ARTIST", "Queen & David Bowie"}, {"ARTISTS", "Queen"}, {"ARTISTS", "David Bowie"}, {"ARTISTSORT", "Queen & Bowie, David"},
		{"ALBUM", "Hot Space"}, {"ALBUMSORT", "Hot Space"}, {"ALBUMARTIST", "Queen"}, {"ALBUMARTISTSORT", "Queen"},
		{"DATE", "1982-05-21"}, {"ORIGINALDATE", "1981-10-26"}, {"GENRE", "Rock"}, {"GENRE", "Pop"},
		{"TRACKNUMBER", "11"}, {"TRACKTOTAL", "11"}, {"DISCNUMBER", "1"}, {"DISCTOTAL", "2"}, {"DISCSUBTITLE", "The Album"},
		{"COMPOSER", "Queen"}, {"COMPOSER", "David Bowie"}, {"LABEL", "EMI"}, {"CATALOGNUMBER", "EMA 797"},
		{"MUSICBRAINZ_TRACKID", "rec-1"}, {"MUSICBRAINZ_RELEASETRACKID", "trk-1"}, {"MUSICBRAINZ_ALBUMID", "alb-1"}, {"MUSICBRAINZ_RELEASEGROUPID", "grp-1"}, {"ISRC", "USXYZ2600001"},
		{"REPLAYGAIN_TRACK_GAIN", "-7.23 dB"}, {"REPLAYGAIN_TRACK_PEAK", "0.988553"}, {"REPLAYGAIN_ALBUM_GAIN", "-6.5 dB"}, {"REPLAYGAIN_ALBUM_PEAK", "1.000000"},
		{"COMMENT", "from the remaster"}, {"MOOD", "Tense"}, {"mixed case key", "kept"},
	}), &audio);
	EXPECT_EQ(t.title, "Under Pressure");
	EXPECT_EQ(t.artists, (Names{"Queen", "David Bowie"}));
	EXPECT_EQ(t.artist, "Queen & David Bowie");                 // the line to show, as written
	EXPECT_EQ(t.artist_text(), "Queen & David Bowie");
	EXPECT_EQ(t.artist_sort, "Queen & Bowie, David");
	EXPECT_EQ(t.album, "Hot Space");
	EXPECT_EQ(t.album_artists, (Names{"Queen"}));
	EXPECT_EQ(t.album_artist_text(), "Queen");
	EXPECT_EQ(t.date, "1982-05-21");
	EXPECT_EQ(t.year(), 1982);
	EXPECT_EQ(t.original_date, "1981-10-26");
	EXPECT_EQ(t.genres, (Names{"Rock", "Pop"}));
	EXPECT_EQ(t.track, 11);
	EXPECT_EQ(t.track_total, 11);
	EXPECT_EQ(t.disc, 1);
	EXPECT_EQ(t.disc_total, 2);
	EXPECT_EQ(t.disc_subtitle, "The Album");
	EXPECT_EQ(t.composers, (Names{"Queen", "David Bowie"}));
	EXPECT_EQ(t.label, "EMI");
	EXPECT_EQ(t.catalog_number, "EMA 797");
	EXPECT_EQ(t.mb_recording_id, "rec-1");
	EXPECT_EQ(t.mb_track_id, "trk-1");
	EXPECT_EQ(t.mb_album_id, "alb-1");
	EXPECT_EQ(t.mb_release_group_id, "grp-1");
	EXPECT_EQ(t.isrc, "USXYZ2600001");
	EXPECT_TRUE(t.track_gain.known);
	EXPECT_DOUBLE_EQ(t.track_gain.db, -7.23);
	EXPECT_DOUBLE_EQ(t.track_gain.peak, 0.988553);
	EXPECT_TRUE(t.album_gain.known);
	EXPECT_DOUBLE_EQ(t.album_gain.db, -6.5);
	EXPECT_EQ(t.comment, "from the remaster");
	EXPECT_FALSE(t.compilation);
	// What has no field of its own is kept, under its name in capitals.
	EXPECT_EQ(other(t, "MOOD"), "Tense");
	EXPECT_EQ(other(t, "MIXED CASE KEY"), "kept");

	EXPECT_EQ(audio.format, "FLAC");
	EXPECT_TRUE(audio.lossless);
	EXPECT_EQ(audio.rate, 44100);
	EXPECT_EQ(audio.channels, 2);
	EXPECT_EQ(audio.bits, 16);
	EXPECT_NEAR(audio.seconds, 2000 / 44100.0, 0.002);
}

// What less careful programs write: one value with separators in it, numbers with their total,
// a year only, the album artist under another name.
TEST(Tags, FlacAsItOftenComes) {
	const Tags t = read("often.flac", test_files::flac_tagged({
		{"title", "  Mrs. Robinson "}, {"artist", "Simon & Garfunkel"}, {"album artist", "Simon & Garfunkel"},
		{"genre", "Folk; Folk Rock;Pop"}, {"tracknumber", "03/12"}, {"discnumber", "2/2"}, {"date", "1968"}, {"ORIGINALYEAR", "1968"},
		{"composer", "Paul Simon"}, {"ORGANIZATION", "Columbia"}, {"COMPILATION", "1"},
	}));
	EXPECT_EQ(t.title, "Mrs. Robinson");
	EXPECT_EQ(t.artists, (Names{"Simon & Garfunkel"}));          // "&" belongs to the name: one artist
	EXPECT_EQ(t.artist_text(), "Simon & Garfunkel");
	EXPECT_EQ(t.album_artists, (Names{"Simon & Garfunkel"}));
	EXPECT_EQ(t.genres, (Names{"Folk", "Folk Rock", "Pop"}));
	EXPECT_EQ(t.track, 3);
	EXPECT_EQ(t.track_total, 12);
	EXPECT_EQ(t.disc, 2);
	EXPECT_EQ(t.disc_total, 2);
	EXPECT_EQ(t.year(), 1968);
	EXPECT_EQ(t.original_date, "1968");
	EXPECT_EQ(t.label, "Columbia");
	EXPECT_TRUE(t.compilation);

	// Lists in one value where they are commonly written so: writers with slashes, genres with commas.
	const Tags lists = read("lists.flac", test_files::flac_tagged({{"COMPOSER", "Lennon/McCartney"}, {"LYRICIST", "Jagger / Richards"}, {"GENRE", "Alternative Rock, Indie Rock,Experimental"},
	                                                                {"ARTIST", "AC/DC"}, {"CONDUCTOR", "Bach, Johann Sebastian"}}));
	EXPECT_EQ(lists.composers, (Names{"Lennon", "McCartney"}));
	EXPECT_EQ(lists.lyricists, (Names{"Jagger", "Richards"}));
	EXPECT_EQ(lists.genres, (Names{"Alternative Rock", "Indie Rock", "Experimental"}));
	EXPECT_EQ(lists.artists, (Names{"AC/DC"}));
	EXPECT_EQ(lists.conductors, (Names{"Bach, Johann Sebastian"}));
	EXPECT_EQ(read("discogs.flac", test_files::flac_tagged({{"GENRE", "Folk, World, & Country"}})).genres, (Names{"Folk, World, & Country"}));

	// What a ripping program writes when it knows nothing counts as nothing.
	const Tags blank = read("blank.flac", test_files::flac_tagged({{"TITLE", "Unknown Track"}, {"ARTIST", "Unknown Artist"}, {"ALBUM", "Unknown Album"}, {"ALBUMARTIST", "[unknown]"},
	                                                                {"GENRE", "Unknown"}, {"COMPOSER", "<Unknown>"}}));
	EXPECT_EQ(blank.title, "");
	EXPECT_TRUE(blank.artists.empty());
	EXPECT_EQ(blank.artist_text(), "");
	EXPECT_EQ(blank.album, "");
	EXPECT_TRUE(blank.album_artists.empty());
	EXPECT_TRUE(blank.genres.empty());
	EXPECT_TRUE(blank.composers.empty());
	EXPECT_EQ(read("named-unknown.flac", test_files::flac_tagged({{"TITLE", "Unknown"}, {"ARTIST", "The Unknown"}})).title, "Unknown");    // a real title

	// Several artists in one value, divided by semicolons: taken apart, and shown joined.
	const Tags two = read("two.flac", test_files::flac_tagged({{"ARTIST", "Miles Davis; John Coltrane"}, {"ALBUMARTIST", "AC/DC"}}));
	EXPECT_EQ(two.artists, (Names{"Miles Davis", "John Coltrane"}));
	EXPECT_EQ(two.artist, "");
	EXPECT_EQ(two.artist_text(), "Miles Davis, John Coltrane");
	EXPECT_EQ(two.album_artists, (Names{"AC/DC"}));              // a slash is not a separator
	EXPECT_EQ(two.year(), 0);
}

TEST(Tags, ClassicalMusic) {
	const Tags t = read("classical.flac", test_files::flac_tagged({
		{"TITLE", "Symphony No. 9 in D minor, Op. 125: II. Molto vivace"},
		{"WORK", "Symphony No. 9 in D minor, Op. 125"}, {"MOVEMENTNAME", "Molto vivace"}, {"MOVEMENT", "2"}, {"MOVEMENTTOTAL", "4"},
		{"COMPOSER", "Ludwig van Beethoven"}, {"CONDUCTOR", "Herbert von Karajan"}, {"LYRICIST", "Friedrich Schiller"},
		{"ARTIST", "Berliner Philharmoniker"}, {"PERFORMER", "Berliner Philharmoniker (orchestra)"},
		{"PERFORMER:SOPRANO VOCALS", "Gundula Janowitz"}, {"PERFORMER:VIOLIN", "Michel Schwalbé"},
	}));
	EXPECT_EQ(t.work, "Symphony No. 9 in D minor, Op. 125");
	EXPECT_EQ(t.movement, "Molto vivace");
	EXPECT_EQ(t.movement_number, 2);
	EXPECT_EQ(t.movement_total, 4);
	EXPECT_EQ(t.composers, (Names{"Ludwig van Beethoven"}));
	EXPECT_EQ(t.conductors, (Names{"Herbert von Karajan"}));
	EXPECT_EQ(t.lyricists, (Names{"Friedrich Schiller"}));
	ASSERT_EQ(t.performers.size(), 3u);
	const auto plays = [&](const std::string& who) {
		for (const auto& [name, role] : t.performers)
			if (name == who) return role;
		return std::string("nobody of that name");
	};
	EXPECT_EQ(plays("Gundula Janowitz"), "soprano vocals");
	EXPECT_EQ(plays("Michel Schwalbé"), "violin");
	EXPECT_EQ(plays("Berliner Philharmoniker"), "orchestra");   // the custom of writing the part in brackets
}

// Writers named in one value with commas between them: taken apart only where every part is a
// whole name, since a name is also written surname first and a band's name may hold a comma.
TEST(Tags, WritersJoinedByCommas) {
	EXPECT_EQ(writers_apart({"Laurence Tolhurst, Robert Smith"}), (Names{"Laurence Tolhurst", "Robert Smith"}));
	EXPECT_EQ(writers_apart({"Jim Morrison, Robby Krieger, Ray Manzarek, John Densmore"}),
	          (Names{"Jim Morrison", "Robby Krieger", "Ray Manzarek", "John Densmore"}));
	EXPECT_EQ(writers_apart({"B.B. King, Joe Josea"}), (Names{"B.B. King", "Joe Josea"}));
	for (const char* one : {"Moreno, Miguel F.", "Bach, Johann Sebastian", "Van Halen, Eddie", "Crosby, Stills, Nash & Young",
	                        "Anonymous, arr. John Lee Hooker", "Ordgreen, Tim \"Izo\"", "Ludwig van Beethoven"})
		EXPECT_EQ(writers_apart({one}), (Names{one})) << one;
	// With what the other dividers took apart, and each name once.
	EXPECT_EQ(writers_apart({"Robert Smith", "Laurence Tolhurst, Robert Smith"}), (Names{"Robert Smith", "Laurence Tolhurst"}));
	const Tags t = read("writers.flac", test_files::flac_tagged({{"TITLE", "A Forest"}, {"COMPOSER", "Laurence Tolhurst, Robert Smith"},
	                                                               {"LYRICIST", "Smith, Robert"}}));
	EXPECT_EQ(t.composers, (Names{"Laurence Tolhurst", "Robert Smith"}));
	EXPECT_EQ(t.lyricists, (Names{"Smith, Robert"}));
}

TEST(Tags, PicturesInFlac) {
	const Bytes front = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4, 5}, back = {0x89, 'P', 'N', 'G', 9, 8, 7};
	std::vector<Picture> pictures;
	const Tags t = read("pictures.flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "With pictures"}})},
	                                                             {6, test_files::flac_picture(4, "image/png", "the back", back)},
	                                                             {6, test_files::flac_picture(3, "image/jpeg", "", front)}}),
	                    nullptr, &pictures);
	EXPECT_EQ(t.title, "With pictures");
	ASSERT_EQ(pictures.size(), 2u);
	EXPECT_EQ(pictures[0].kind, "Back Cover");
	EXPECT_EQ(pictures[0].mime, "image/png");
	EXPECT_EQ(pictures[0].description, "the back");
	EXPECT_EQ(pictures[0].data, back);
	EXPECT_EQ(pictures[1].kind, "Front Cover");
	EXPECT_EQ(pictures[1].data, front);
}

// ID3v2.4 as in MP3 files: the same shape comes out as from a FLAC file.
TEST(Tags, Mp3) {
	using namespace test_files;
	const Bytes cover = {0xFF, 0xD8, 0xFF, 0xE0, 42};
	Bytes ufid;
	put_text(ufid, "http://musicbrainz.org");
	ufid.push_back(0);
	put_text(ufid, "rec-9");
	Bytes lyrics = {3, 'e', 'n', 'g', 0};
	put_text(lyrics, "Is this the real life?");
	Bytes players = {3};
	for (const char* s : {"guitar", "Brian May", "drums", "Roger Taylor"}) {
		put_text(players, s);
		players.push_back(0);
	}
	players.pop_back();
	FileAudio audio;
	std::vector<Picture> pictures;
	const Tags t = read("song.mp3", mp3_tagged(id3_tag({
		id3_text("TIT2", {"Bohemian Rhapsody"}), id3_text("TPE1", {"Queen", "Somebody Else"}), id3_text("TPE2", {"Queen"}), id3_text("TALB", {"A Night at the Opera"}),
		id3_text("TSOP", {"Queen"}), id3_text("TSO2", {"Queen"}), id3_text("TSOA", {"Night at the Opera, A"}), id3_text("TSOT", {"Bohemian Rhapsody"}),
		id3_text("TDRC", {"1975-11-21"}), id3_text("TDOR", {"1975-10-31"}), id3_text("TCON", {"Rock", "Progressive Rock"}),
		id3_text("TRCK", {"11/12"}), id3_text("TPOS", {"1/1"}), id3_text("TCOM", {"Freddie Mercury"}), id3_text("TPUB", {"EMI"}),
		id3_text("TCMP", {"1"}), id3_text("TSST", {"Side Two"}), id3_text("TIT3", {"single version"}),
		id3_user_text("CATALOGNUMBER", {"EMTC 103"}), id3_user_text("MusicBrainz Album Id", {"alb-9"}), id3_user_text("MusicBrainz Release Group Id", {"grp-9"}),
		id3_user_text("MusicBrainz Release Track Id", {"trk-9"}), id3_user_text("ARTISTS", {"Queen", "Somebody Else"}),
		id3_user_text("REPLAYGAIN_TRACK_GAIN", {"+1.50 dB"}), id3_user_text("replaygain_album_gain", {"-0.25 dB"}), id3_user_text("My Own", {"thing"}),
		id3_frame("UFID", ufid), id3_frame("USLT", lyrics), id3_frame("TMCL", players), id3_picture(3, "image/jpeg", "front", cover),
	})), &audio, &pictures);
	EXPECT_EQ(t.title, "Bohemian Rhapsody");
	EXPECT_EQ(t.artists, (Names{"Queen", "Somebody Else"}));
	EXPECT_EQ(t.artist_text(), "Queen, Somebody Else");
	EXPECT_EQ(t.album_artists, (Names{"Queen"}));
	EXPECT_EQ(t.album, "A Night at the Opera");
	EXPECT_EQ(t.album_sort, "Night at the Opera, A");
	EXPECT_EQ(t.artist_sort, "Queen");
	EXPECT_EQ(t.album_artist_sort, "Queen");
	EXPECT_EQ(t.date, "1975-11-21");
	EXPECT_EQ(t.original_date, "1975-10-31");
	EXPECT_EQ(t.genres, (Names{"Rock", "Progressive Rock"}));
	EXPECT_EQ(t.track, 11);
	EXPECT_EQ(t.track_total, 12);
	EXPECT_EQ(t.disc, 1);
	EXPECT_EQ(t.disc_total, 1);
	EXPECT_EQ(t.disc_subtitle, "Side Two");
	EXPECT_EQ(t.subtitle, "single version");
	EXPECT_EQ(t.composers, (Names{"Freddie Mercury"}));
	EXPECT_EQ(t.label, "EMI");
	EXPECT_TRUE(t.compilation);
	EXPECT_EQ(t.catalog_number, "EMTC 103");
	EXPECT_EQ(t.mb_recording_id, "rec-9");
	EXPECT_EQ(t.mb_album_id, "alb-9");
	EXPECT_EQ(t.mb_release_group_id, "grp-9");
	EXPECT_EQ(t.mb_track_id, "trk-9");
	EXPECT_TRUE(t.track_gain.known);
	EXPECT_DOUBLE_EQ(t.track_gain.db, 1.5);
	EXPECT_TRUE(t.album_gain.known);
	EXPECT_DOUBLE_EQ(t.album_gain.db, -0.25);
	EXPECT_EQ(t.lyrics, "Is this the real life?");
	EXPECT_EQ(other(t, "MY OWN"), "thing");
	ASSERT_EQ(t.performers.size(), 2u);
	EXPECT_EQ(t.performers[0].second + ": " + t.performers[0].first + ", " + t.performers[1].second + ": " + t.performers[1].first,
	          "drums: Roger Taylor, guitar: Brian May");
	ASSERT_EQ(pictures.size(), 1u);
	EXPECT_EQ(pictures[0].kind, "Front Cover");
	EXPECT_EQ(pictures[0].mime, "image/jpeg");
	EXPECT_EQ(pictures[0].data, cover);
	EXPECT_EQ(audio.format, "MP3");
	EXPECT_FALSE(audio.lossless);
	EXPECT_EQ(audio.rate, 44100);
	EXPECT_EQ(audio.kbps, 128);
	EXPECT_NEAR(audio.seconds, 40 * 1152 / 44100.0, 0.05);
}

// Classical music in ID3v2, as the larger taggers and music programs write it.
TEST(Tags, Mp3Classical) {
	using namespace test_files;
	const Tags t = read("movement.mp3", mp3_tagged(id3_tag({
		id3_text("TIT2", {"II. Molto vivace"}), id3_text("TIT1", {"Symphony No. 9"}), id3_text("MVNM", {"Molto vivace"}), id3_text("MVIN", {"2/4"}),
		id3_text("TPE3", {"Herbert von Karajan"}), id3_text("TEXT", {"Friedrich Schiller"}), id3_text("TCOM", {"Ludwig van Beethoven"}),
	})));
	EXPECT_EQ(t.work, "Symphony No. 9");
	EXPECT_EQ(t.movement, "Molto vivace");
	EXPECT_EQ(t.movement_number, 2);
	EXPECT_EQ(t.movement_total, 4);
	EXPECT_EQ(t.conductors, (Names{"Herbert von Karajan"}));
	EXPECT_EQ(t.lyricists, (Names{"Friedrich Schiller"}));
}

// An older tag (ID3v2.3, text in Latin-1) with a slash in a name, and a genre given as a number.
TEST(Tags, Mp3WithAnOlderTag) {
	using namespace test_files;
	const auto latin = [](const char* id, const std::string& text) {
		Bytes c = {0};
		c.insert(c.end(), text.begin(), text.end());
		return id3_frame(id, c, 3);
	};
	const Tags t = read("old.mp3", mp3_tagged(id3_tag({latin("TPE1", "AC/DC"), latin("TIT2", "T.N.T."), latin("TYER", "1975"), latin("TCON", "(17)"),
	                                                    latin("TALB", "Caf\xE9 del Mar")}, 3)));
	EXPECT_EQ(t.artists, (Names{"AC/DC"}));
	EXPECT_EQ(t.title, "T.N.T.");
	EXPECT_EQ(t.year(), 1975);
	EXPECT_EQ(t.genres, (Names{"Rock"}));
	EXPECT_EQ(t.album, "Caf\xC3\xA9 del Mar");                   // text comes out as UTF-8 whatever it was written in
}

TEST(Tags, DsfAndDsdiff) {
	using namespace test_files;
	const Bytes tag = id3_tag({id3_text("TIT2", {"So What"}), id3_text("TPE1", {"Miles Davis"}), id3_text("TALB", {"Kind of Blue"}), id3_text("TRCK", {"1"}),
	                           id3_text("TDRC", {"1959"}), id3_text("TCON", {"Jazz"})});
	FileAudio audio;
	Tags t = read("tagged.dsf", dsf_tagged(tag), &audio);
	EXPECT_EQ(t.title, "So What");
	EXPECT_EQ(t.artists, (Names{"Miles Davis"}));
	EXPECT_EQ(t.album, "Kind of Blue");
	EXPECT_EQ(t.track, 1);
	EXPECT_EQ(t.year(), 1959);
	EXPECT_EQ(audio.format, "DSF");
	EXPECT_EQ(audio.rate, 2822400);
	EXPECT_EQ(audio.bits, 1);
	EXPECT_EQ(audio.channels, 2);
	EXPECT_TRUE(audio.lossless);
	EXPECT_NEAR(audio.seconds, 2 * 4096 * 8 / 2822400.0, 0.002);

	// A file without any tag is not an error: everything is empty.
	t = read("bare.dsf", dsf_tagged({}));
	EXPECT_EQ(t.title, "");
	EXPECT_TRUE(t.artists.empty());

	// DSDIFF: the tag that taggers add wins; the format's own texts are used where there is none.
	t = read("tagged.dff", dsdiff_tagged("Davis, Miles", "SO WHAT", tag), &audio);
	EXPECT_EQ(t.title, "So What");
	EXPECT_EQ(t.artists, (Names{"Miles Davis"}));
	EXPECT_EQ(t.album, "Kind of Blue");
	EXPECT_EQ(audio.format, "DSDIFF");
	EXPECT_EQ(audio.rate, 2822400);
	EXPECT_NEAR(audio.seconds, 0.1, 0.002);
	t = read("own.dff", dsdiff_tagged("Miles Davis", "Blue in Green", {}));
	EXPECT_EQ(t.title, "Blue in Green");
	EXPECT_EQ(t.artists, (Names{"Miles Davis"}));
	EXPECT_EQ(t.album, "");
}

// One reader takes MP3, its older layers and AAC as a bare stream: each is called what it is.
// (A file of the last kind was shown as "MP3" until someone asked which formats are played.)
TEST(Tags, TheFamilyOfMp3IsToldApart) {
	FileAudio audio;
	read("plain.mp3", test_files::mp3_tagged({}), &audio);
	EXPECT_EQ(audio.format, "MP3");
	read("older.mp2", test_files::mp2_frames(), &audio);
	EXPECT_EQ(audio.format, "MP2");
	read("bare.aac", test_files::aac_stream(), &audio);
	EXPECT_EQ(audio.format, "AAC");
	EXPECT_EQ(audio.rate, 44100);
	EXPECT_EQ(audio.channels, 2);
}

TEST(Tags, WavAndFilesThatAreNotAudio) {
	FileAudio audio;
	const Tags t = read("info.wav", test_files::wav_with_info({{"INAM", "Take Five"}, {"IART", "The Dave Brubeck Quartet"}, {"IPRD", "Time Out"}, {"ICRD", "1959"}, {"IGNR", "Jazz"}}), &audio);
	EXPECT_EQ(t.title, "Take Five");
	EXPECT_EQ(t.artists, (Names{"The Dave Brubeck Quartet"}));
	EXPECT_EQ(t.album, "Time Out");
	EXPECT_EQ(t.year(), 1959);
	EXPECT_EQ(audio.format, "WAV");
	EXPECT_EQ(audio.bits, 16);

	Tags none;
	std::string error;
	EXPECT_FALSE(read_tags(test_files::write_file("notes.txt", Bytes{'h', 'e', 'l', 'l', 'o'}), none, nullptr, nullptr, &error));
	EXPECT_FALSE(error.empty());
	EXPECT_FALSE(read_tags((test_files::temp_dir() / "is-not-there.flac").generic_string(), none, nullptr, nullptr, &error));
	// A file that only carries the name of a format: no tags, and no crash.
	Bytes junk(5000);
	for (size_t i = 0; i < junk.size(); ++i) junk[i] = (uint8_t)(i * 131 + 17);
	read_tags(test_files::write_file("junk.flac", junk), none);
	read_tags(test_files::write_file("junk.mp3", junk), none);
	read_tags(test_files::write_file("junk.dsf", junk), none);
	EXPECT_EQ(none.title, "");
}

// Ratings other programs write into files, in the scales they write them: ID3's POPM (Windows
// Media Player's stars and MusicBee's halves), FMPS_RATING (a fraction), RATING (stars, tenths,
// hundredths) and RATING:<who>. None of it is kept as an "other" tag.
TEST(Tags, RatingsOtherProgramsWrote) {
	using namespace test_files;
	const auto popm = [](const std::string& who, int value) {
		Bytes b(who.begin(), who.end());
		b.push_back(0);
		b.push_back((uint8_t)value);
		for (int i = 0; i < 4; ++i) b.push_back(0);
		return id3_frame("POPM", b);
	};
	EXPECT_EQ(read("popm-wmp.mp3", mp3_tagged(id3_tag({id3_text("TIT2", {"A"}), popm("Windows Media Player 9 Series", 196)}))).rating, 8);
	EXPECT_EQ(read("popm-half.mp3", mp3_tagged(id3_tag({popm("MusicBee", 242)}))).rating, 9);
	EXPECT_EQ(read("popm-first.mp3", mp3_tagged(id3_tag({popm("no@rating", 0), popm("Windows Media Player 9 Series", 1)}))).rating, 2);
	EXPECT_EQ(read("popm-23.mp3", mp3_tagged(id3_tag({popm("x", 128)}, 3))).rating, 6);
	EXPECT_EQ(read("popm-strawberry.mp3", mp3_tagged(id3_tag({popm("", 0xC0)}))).rating, 8);    // Strawberry's four stars
	EXPECT_EQ(read("popm-traktor1.mp3", mp3_tagged(id3_tag({popm("traktor@native-instruments.de", 51)}))).rating, 2);
	EXPECT_EQ(read("popm-traktor2.mp3", mp3_tagged(id3_tag({popm("traktor@native-instruments.de", 102)}))).rating, 4);
	EXPECT_EQ(read("fmps.mp3", mp3_tagged(id3_tag({id3_user_text("FMPS_Rating", {"0.8"})}))).rating, 8);
	EXPECT_EQ(read("none.mp3", mp3_tagged(id3_tag({id3_text("TIT2", {"A"})}))).rating, 0);
	EXPECT_EQ(read("fmps.flac", flac_tagged({{"FMPS_RATING", "0.6"}})).rating, 6);
	EXPECT_EQ(read("fmps-five.flac", flac_tagged({{"FMPS_RATING", "1"}})).rating, 10);       // Strawberry's five stars
	EXPECT_EQ(read("fmps-five.mp3", mp3_tagged(id3_tag({id3_user_text("FMPS_Rating", {"1"})}))).rating, 10);
	EXPECT_EQ(read("stars.flac", flac_tagged({{"RATING", "4"}})).rating, 8);
	EXPECT_EQ(read("halfstars.flac", flac_tagged({{"RATING", "3.5"}})).rating, 7);
	EXPECT_EQ(read("hundred.flac", flac_tagged({{"RATING", "80"}})).rating, 8);
	EXPECT_EQ(read("comma.flac", flac_tagged({{"RATING", "0,4"}})).rating, 4);
	EXPECT_EQ(read("who.flac", flac_tagged({{"RATING:quodlibet@sacredchao.net", "0.2"}})).rating, 2);
	const Tags junk = read("junk.flac", flac_tagged({{"RATING", "great"}, {"TITLE", "A"}}));
	EXPECT_EQ(junk.rating, 0);
	EXPECT_EQ(other(junk, "RATING"), "");
	EXPECT_EQ(other(read("who2.flac", flac_tagged({{"RATING:someone", "0.2"}})), "RATING:SOMEONE"), "");
	// Each rating written as POPM reads back as itself.
	for (int r = 0; r <= 10; ++r) EXPECT_EQ(rating_from_popm(popm_from_rating(r)), r) << r;
	EXPECT_EQ(rating_from_text("-3"), 0);
	EXPECT_EQ(rating_from_text("1000"), 0);
	EXPECT_EQ(rating_from_text("1"), 2);           // one star, not all of a fraction
	EXPECT_EQ(rating_from_text("1.0"), 10);
}
