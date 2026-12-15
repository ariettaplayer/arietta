// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The texts of an SACD image, read from images the tests build (sacd_test_image.h).
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "engine/sacd_source.h"
#include "engine/sacd_text.h"
#include "sacd_test_image.h"

using namespace arietta;

namespace {

// A disc with three short tracks; the audio is DSD silence.
sacd_test::ImageSpec disc_with(std::vector<sacd_test::Track> tracks) {
	sacd_test::ImageSpec spec;
	unsigned frames = 2;
	for (sacd_test::Track& t : tracks) {
		t.first_frame = frames;
		t.frames = 4;
		frames += 4;
	}
	spec.tracks = std::move(tracks);
	spec.frames.assign(frames, std::vector<uint8_t>(4704 * 2, 0x69));
	return spec;
}

SacdDiscText read(const std::string& name, const sacd_test::ImageSpec& spec) {
	const sacd_test::Image image = sacd_test::write_image(name, spec);
	SacdDiscText text;
	std::string error;
	EXPECT_TRUE(read_sacd_text(image.path, text, &error)) << error;
	return text;
}

}  // namespace

TEST(SacdText, EverythingTheDiscSays) {
	sacd_test::ImageSpec spec = disc_with({
		{0, 0, "Say When", "Giles Travis", "Giles Travis", "XXAB15900113", 14},
		{0, 0, "  Teddy   Freeloader ", "", "", "", 0},
		{0, 0, "", "Will Bevans", "", "XXAB1590011 ", 29},
	});
	spec.album_title = "Shades of Green  ";
	spec.album_artist = "Giles Travis";
	spec.album_publisher = "Meridian";
	spec.disc_title = "Shades of Green (Disc 2)";
	spec.disc_artist = "The Giles Travis Sextet";
	spec.album_catalog = "MR 12345";
	spec.disc_catalog = "MR 12345-2";
	spec.year = 1999;
	spec.month = 6;
	spec.day = 8;
	spec.genre = 14;
	spec.set_size = 3;
	spec.set_number = 2;
	const sacd_test::Image image = sacd_test::write_image("texts.iso", spec);
	SacdDiscText t;
	ASSERT_TRUE(read_sacd_text(image.path, t));
	EXPECT_EQ(t.album, "Shades of Green");
	EXPECT_EQ(t.album_artist, "Giles Travis");
	EXPECT_EQ(t.album_publisher, "Meridian");
	EXPECT_EQ(t.disc_title, "Shades of Green (Disc 2)");
	EXPECT_EQ(t.disc_artist, "The Giles Travis Sextet");
	EXPECT_EQ(t.title(), "Shades of Green");
	EXPECT_EQ(t.artist(), "Giles Travis");
	EXPECT_EQ(t.album_catalog_number, "MR 12345");                // the padding of the field is gone
	EXPECT_EQ(t.disc_catalog_number, "MR 12345-2");
	EXPECT_EQ(t.date, "1999-06-08");
	EXPECT_EQ(t.genre, "Jazz");
	EXPECT_EQ(t.disc_number, 2u);
	EXPECT_EQ(t.disc_total, 3u);
	ASSERT_EQ(t.areas.size(), 1u);
	const SacdAreaText& a = t.areas[0];
	EXPECT_EQ(a.area, TrackRef::Area::Stereo);
	EXPECT_EQ(a.channels, 2u);
	EXPECT_FALSE(a.dst);
	ASSERT_EQ(a.tracks.size(), 3u);
	EXPECT_EQ(a.tracks[0].title, "Say When");                      // not "2CH - 01 - Say When"
	EXPECT_EQ(a.tracks[0].performer, "Giles Travis");
	EXPECT_EQ(a.tracks[0].composer, "Giles Travis");
	EXPECT_EQ(a.tracks[0].isrc, "XXAB15900113");
	EXPECT_EQ(a.tracks[0].genre, "Jazz");
	EXPECT_FALSE(t.swapped_back);
	EXPECT_EQ(a.tracks[1].title, "Teddy Freeloader");
	EXPECT_EQ(a.tracks[1].performer, "");
	EXPECT_EQ(a.tracks[1].isrc, "");
	EXPECT_EQ(a.tracks[1].genre, "");
	EXPECT_EQ(a.tracks[2].title, "");
	EXPECT_EQ(a.tracks[2].isrc, "");                              // a code with a blank in it is not one
	EXPECT_EQ(a.tracks[2].genre, "Blues");
	for (const SacdTrackText& track : a.tracks) EXPECT_NEAR(track.seconds, 4 / 75.0, 1e-9);

	// The player's source gives the same texts: the track's own performer where it has one, the
	// album's artist otherwise, and no title made up from the area and the track number.
	SacdSource first({image.path, 0}, SacdSource::Kind::Iso);
	EXPECT_EQ(first.info().title, "Say When");
	EXPECT_EQ(first.info().artist, "Giles Travis");
	EXPECT_EQ(first.info().album, "Shades of Green");
	EXPECT_EQ(first.info().date, "1999-06-08");
	EXPECT_EQ(first.info().genre, "Jazz");
	EXPECT_EQ(first.info().track_number, 1u);
	SacdSource third({image.path, 2}, SacdSource::Kind::Iso);
	EXPECT_EQ(third.info().artist, "Will Bevans");
	EXPECT_EQ(third.info().genre, "Blues");
	EXPECT_EQ(third.info().title, "texts");                       // a track without a title: the file's name
}

TEST(SacdText, WhatADiscLeavesOut) {
	sacd_test::ImageSpec spec = disc_with({{0, 0, "Only"}});
	spec.album_title = "";
	spec.album_artist = "";
	spec.disc_title = "The Disc";
	spec.disc_artist = "Its Artist";
	spec.year = 2003;
	const SacdDiscText t = read("sparse.iso", spec);
	EXPECT_EQ(t.album, "");
	EXPECT_EQ(t.title(), "The Disc");                             // the disc's own texts stand in for the album's
	EXPECT_EQ(t.artist(), "Its Artist");
	EXPECT_EQ(t.date, "2003");
	EXPECT_EQ(t.genre, "");
	EXPECT_EQ(t.disc_number, 0u);                                 // one disc: not part of a set
	EXPECT_EQ(t.disc_total, 0u);
	EXPECT_EQ(t.album_catalog_number, "");

	spec.month = 11;
	EXPECT_EQ(read("month.iso", spec).date, "2003-11");
	spec.year = 0;
	EXPECT_EQ(read("undated.iso", spec).date, "");

	SacdDiscText none;
	std::string error;
	EXPECT_FALSE(read_sacd_text(test_files::write_file("not-a-disc.iso", test_files::Bytes(4000000, 7)), none, &error));
	EXPECT_FALSE(error.empty());
	EXPECT_FALSE(read_sacd_text((test_files::temp_dir() / "no-such.iso").generic_string(), none, &error));
}

// Discs that have the album's title and artist the wrong way round, as some real ones do.
TEST(SacdText, TitleAndArtistTheWrongWayRound) {
	sacd_test::ImageSpec spec = disc_with({{0, 0, "Lights in My Eyes", "Glass Harbour"}, {0, 0, "Quiet Perfection", "GLASS HARBOUR"}, {0, 0, "No performer here"}});
	spec.album_title = "Glass Harbour";
	spec.album_artist = "Northern Lights";
	spec.disc_title = "Glass Harbour";
	spec.disc_artist = "Northern Lights";
	spec.genre = 23;
	const sacd_test::Image image = sacd_test::write_image("swapped.iso", spec);
	SacdDiscText t;
	ASSERT_TRUE(read_sacd_text(image.path, t));
	EXPECT_EQ(t.album, "Northern Lights");
	EXPECT_EQ(t.album_artist, "Glass Harbour");
	EXPECT_EQ(t.disc_title, "Northern Lights");
	EXPECT_EQ(t.disc_artist, "Glass Harbour");
	EXPECT_TRUE(t.swapped_back);
	EXPECT_EQ(t.genre, "Rock");                                    // the disc format's table says "Rock Music"
	SacdSource first({image.path, 0}, SacdSource::Kind::Iso);
	EXPECT_EQ(first.info().album, "Northern Lights");
	EXPECT_EQ(first.info().artist, "Glass Harbour");

	// Left alone: an album named after its artist, tracks by several performers, tracks that name none.
	spec.album_artist = "Glass Harbour";
	spec.disc_artist = "Glass Harbour";
	EXPECT_FALSE(read("self-titled.iso", spec).swapped_back);
	sacd_test::ImageSpec various = disc_with({{0, 0, "One", "First Band"}, {0, 0, "Two", "Second Band"}});
	various.album_title = "First Band";
	various.album_artist = "A Compilation";
	const SacdDiscText v = read("various.iso", various);
	EXPECT_FALSE(v.swapped_back);
	EXPECT_EQ(v.album, "First Band");
	sacd_test::ImageSpec silent = disc_with({{0, 0, "One"}, {0, 0, "Two"}});
	silent.album_title = "Somebody";
	silent.album_artist = "Something";
	EXPECT_EQ(read("no-performers.iso", silent).album, "Somebody");
}

// Text comes out as UTF-8 whatever the character set of the disc.
TEST(SacdText, CharacterSets) {
	const auto titled = [](const std::string& name, uint8_t set, const std::string& album, const std::string& track) {
		sacd_test::ImageSpec spec = disc_with({{0, 0, track}});
		spec.character_set = set;
		spec.album_title = album;
		const SacdDiscText t = read(name, spec);
		return t.album + " | " + (t.areas.empty() || t.areas[0].tracks.empty() ? std::string("?") : t.areas[0].tracks[0].title);
	};
	// ISO 646 is plain ASCII: a backslash and a tilde stay what they are.
	EXPECT_EQ(titled("ascii.iso", CHAR_SET_ISO646, "AC\\DC ~ Live", "Tilde~"), "AC\\DC ~ Live | Tilde~");
	// A disc that says ISO 646 and has accented letters all the same: they are ISO 8859-1.
	EXPECT_EQ(titled("accents.iso", CHAR_SET_ISO646, "Caf\xE9 del Mar", "D\xE9j\xE0 vu"), "Caf\xC3\xA9 del Mar | D\xC3\xA9j\xC3\xA0 vu");
	EXPECT_EQ(titled("latin1.iso", CHAR_SET_ISO8859_1, "\xDC" "ber", "Stra\xDF" "e"), "\xC3\x9C" "ber | Stra\xC3\x9F" "e");
	EXPECT_EQ(titled("latin1esc.iso", CHAR_SET_ISO8859_1_ESC, "Bj\xF6rk", "J\xF3ga"), "Bj\xC3\xB6rk | J\xC3\xB3ga");
	// Japanese (Shift-JIS): "日本" and "音楽".
	EXPECT_EQ(titled("japanese.iso", CHAR_SET_RIS506, "\x93\xFA\x96\x7B", "\x89\xB9\x8A\x79"), "\xE6\x97\xA5\xE6\x9C\xAC | \xE9\x9F\xB3\xE6\xA5\xBD");
	// Korean (KS C 5601): "한국" and "음악".
	EXPECT_EQ(titled("korean.iso", CHAR_SET_KSC5601, "\xC7\xD1\xB1\xB9", "\xC0\xBD\xBE\xC7"), "\xED\x95\x9C\xEA\xB5\xAD | \xEC\x9D\x8C\xEC\x95\x85");
	// Chinese (GB 2312): "中国" and "音乐".
	EXPECT_EQ(titled("chinese.iso", CHAR_SET_GB2312, "\xD6\xD0\xB9\xFA", "\xD2\xF4\xC0\xD6"), "\xE4\xB8\xAD\xE5\x9B\xBD | \xE9\x9F\xB3\xE4\xB9\x90");
	// Chinese (Big5): "中文" and "音樂".
	EXPECT_EQ(titled("big5.iso", CHAR_SET_BIG5, "\xA4\xA4\xA4\xE5", "\xAD\xB5\xBC\xD6"), "\xE4\xB8\xAD\xE6\x96\x87 | \xE9\x9F\xB3\xE6\xA8\x82");
	// Bytes that are not text of the declared set do not come out as broken UTF-8.
	const std::string odd = titled("odd.iso", CHAR_SET_KSC5601, "A\xFF" "B", "ok");
	EXPECT_EQ(clean_disc_text(odd), odd);
	EXPECT_EQ(odd, "A\xC3\xBF" "B | ok");
}

TEST(SacdText, CleaningAText) {
	EXPECT_EQ(clean_disc_text("  two   words  "), "two words");
	EXPECT_EQ(clean_disc_text("tab\tand\nnewline\r\n"), "tab and newline");
	EXPECT_EQ(clean_disc_text("wide\xE3\x80\x80space"), "wide space");
	EXPECT_EQ(clean_disc_text("no\xC2\xA0" "break"), "no break");
	EXPECT_EQ(clean_disc_text(std::string("bell\x07" "s")), "bell s");
	EXPECT_EQ(clean_disc_text("\xE6\x97\xA5\xE6\x9C\xAC"), "\xE6\x97\xA5\xE6\x9C\xAC");          // good UTF-8 is left alone
	EXPECT_EQ(clean_disc_text("caf\xE9"), "caf\xC3\xA9");                                        // a stray byte: ISO 8859-1
	EXPECT_EQ(clean_disc_text("cut \xE6\x97"), "cut \xC3\xA6");                                  // a character cut in half: what can be kept
	EXPECT_EQ(clean_disc_text("\xC0\xAF"), "\xC3\x80\xC2\xAF");                                  // an overlong form is not UTF-8
	EXPECT_EQ(clean_disc_text(""), "");
	EXPECT_EQ(clean_disc_text("   "), "");
}
