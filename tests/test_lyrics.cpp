// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The words of a song (library/lyrics.h): read from text with times and without, found beside
// a file and in its tags, on files the tests write byte by byte. The words are made up.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <tuple>
#include <vector>
#include <cmath>

#include "library/lyrics.h"
#include "library/probe.h"
#include "library/tags.h"
#include "tag_test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

struct Place {
	fs::path root;
	explicit Place(const std::string& name) {
		root = test_files::temp_dir() / name;
		fs::remove_all(root);
		fs::create_directories(root);
	}
	std::string put(const std::string& inside, const Bytes& data) {
		const fs::path path = root / inside;
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		EXPECT_NE(f, nullptr);
		if (f) {
			std::fwrite(data.data(), 1, data.size(), f);
			std::fclose(f);
		}
		return path.generic_string();
	}
	std::string put(const std::string& inside, const std::string& text) { return put(inside, Bytes(text.begin(), text.end())); }
};

using Line = std::pair<double, std::string>;
std::vector<Line> lines_of(const Lyrics& lyrics) {
	std::vector<Line> out;
	for (const LyricLine& l : lyrics.lines) out.emplace_back(l.at, l.text);
	return out;
}

// The pieces of a line as text and times, to the millisecond.
using Piece = std::tuple<std::string, double, double>;
std::vector<Piece> pieces_of(const LyricLine& line) {
	std::vector<Piece> out;
	for (const LyricPiece& p : line.pieces) out.emplace_back(p.text, std::round(p.from * 1000) / 1000, std::round(p.to * 1000) / 1000);
	return out;
}

TrackRef file(const std::string& path) {
	TrackRef ref;
	ref.path = path;
	return ref;
}

// ID3's frame for plain words: how the text is written (UTF-8), a language, a description, the words.
Bytes id3_words(const std::string& description, const std::string& words) {
	Bytes c = {3, 'e', 'n', 'g'};
	c.insert(c.end(), description.begin(), description.end());
	c.push_back(0);
	c.insert(c.end(), words.begin(), words.end());
	return test_files::id3_frame("USLT", c);
}

// ID3's frame for words with times: pieces of text, each with a time behind it. `unit`: 2 for
// milliseconds, 1 for frames of MPEG audio. `kind`: 1 for the words of the song.
Bytes id3_timed_words(const std::vector<std::pair<std::string, uint32_t>>& pieces, unsigned unit = 2, unsigned kind = 1) {
	Bytes c = {3, 'e', 'n', 'g', (uint8_t)unit, (uint8_t)kind, 0};
	for (const auto& [words, time] : pieces) {
		c.insert(c.end(), words.begin(), words.end());
		c.push_back(0);
		test_files::put_be(c, time, 4);
	}
	return test_files::id3_frame("SYLT", c);
}

}  // namespace

TEST(Lyrics, LinesWithTheirTimes) {
	const Lyrics l = parse_lyrics("[ar:Somebody]\n[ti:A Song]\n[length:03:20]\n[00:12.30]First line\n[00:17]Second line\n[01:02.5]Third\n[10:00.125]Fourth, late\n");
	EXPECT_TRUE(l.timed);
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{12.3, "First line"}, {17.0, "Second line"}, {62.5, "Third"}, {600.125, "Fourth, late"}}));
	EXPECT_EQ(l.plain(), "First line\nSecond line\nThird\nFourth, late\n");
}

TEST(Lyrics, ALineThatComesMoreThanOnceAndLinesOutOfOrder) {
	const Lyrics l = parse_lyrics("[00:30.00][01:30.00] [02:30.00]The chorus\n[00:10.00]A verse\n[02:00.00]Another verse\n");
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{10, "A verse"}, {30, "The chorus"}, {90, "The chorus"}, {120, "Another verse"}, {150, "The chorus"}}));
}

TEST(Lyrics, TheTimesOfWordsAreLeftOutAndOldWaysOfWritingTimesAreRead) {
	const Lyrics l = parse_lyrics("[00:21.00]<00:21.00>Word <00:21.40>by <00:21.90>word\r\n[00:25:50]with a colon\r\n[00:30,25]with a comma\r[1:05.1]one digit\n");
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{21, "Word by word"}, {25.5, "with a colon"}, {30.25, "with a comma"}, {65.1, "one digit"}}));
}

TEST(Lyrics, AnOffsetMovesEverything) {
	// A positive number means sooner; no time goes below nought.
	EXPECT_EQ(lines_of(parse_lyrics("[offset:+500]\n[00:00.20]a\n[00:10.00]b\n")), (std::vector<Line>{{0, "a"}, {9.5, "b"}}));
	EXPECT_EQ(lines_of(parse_lyrics("[00:10.00]b\n[offset: -1500]\n")), (std::vector<Line>{{11.5, "b"}}));
}

TEST(Lyrics, ALineWithoutATimeBelongsToTheOneBeforeIt) {
	const Lyrics l = parse_lyrics("A heading\n\n[00:05.00]Ich gehe\nI walk\n[00:09.00]\n[00:12.00]nach Haus\nhome\n\n[by:somebody]\n[00:20.00]\n");
	ASSERT_TRUE(l.timed);
	// The heading has no time; the time with nothing to sing in the middle stays (a break), the one at the end goes.
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{-1, "A heading"}, {5, "Ich gehe\nI walk"}, {9, ""}, {12, "nach Haus\nhome"}}));
	EXPECT_EQ(l.line_at(0), -1);
	EXPECT_EQ(l.line_at(4.99), -1);
	EXPECT_EQ(l.line_at(5), 1);
	EXPECT_EQ(l.line_at(10), 2);
	EXPECT_EQ(l.line_at(500), 3);
}

TEST(Lyrics, TwoLinesAtOneTime) {
	const Lyrics l = parse_lyrics("[00:05.00]the words\n[00:05.00]their translation\n[00:09.00]next\n");
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{5, "the words"}, {5, "their translation"}, {9, "next"}}));
	EXPECT_EQ(l.line_at(6), 1);                         // the last of the two; whoever shows them lights both
}

TEST(Lyrics, PlainWords) {
	const Lyrics l = parse_lyrics("\n\n[Verse 1: Somebody]\nA line\nanother  \n\n\n\n[Chorus]\nla la [softly]\n[ti:A Song]\n\n");
	EXPECT_FALSE(l.timed);
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{-1, "[Verse 1: Somebody]"}, {-1, "A line"}, {-1, "another"}, {-1, ""}, {-1, "[Chorus]"}, {-1, "la la [softly]"}}));
	EXPECT_EQ(l.line_at(100), -1);
	EXPECT_TRUE(parse_lyrics("").empty());
	EXPECT_TRUE(parse_lyrics("  \n\n \r\n").empty());
	EXPECT_TRUE(parse_lyrics("[ar:Somebody]\n[ti:A Song]\n").empty());
}

TEST(Lyrics, WhatLooksLikeATimeAndIsNone) {
	// Numbers in square brackets that are no time stay words.
	const Lyrics l = parse_lyrics("[1234]\n[12:99]\n[ab:cd.ef]\n[00:10\n12:30]\n");
	EXPECT_FALSE(l.timed);
	EXPECT_EQ(l.lines.size(), 5u);
	// Times with not a word to any of them are nothing to follow.
	const Lyrics empty = parse_lyrics("[00:01.00]\n[00:02.00]\n");
	EXPECT_FALSE(empty.timed);
	EXPECT_TRUE(empty.empty());
}

TEST(Lyrics, TimedTextComesBackAsItWas) {
	const std::vector<LyricLine> lines = {{0, "at the start"}, {12.345, "later"}, {3723.5, "after an hour"}, {-1, "no time"}};
	EXPECT_EQ(timed_text(lines), "[00:00.000]at the start\n[00:12.345]later\n[62:03.500]after an hour\nno time\n");
	const Lyrics back = parse_lyrics(timed_text({{0, "at the start"}, {12.345, "later"}, {3723.5, "after an hour"}}));
	EXPECT_EQ(lines_of(back), (std::vector<Line>{{0, "at the start"}, {12.345, "later"}, {3723.5, "after an hour"}}));
}

TEST(Lyrics, AnyTextIsReadWithoutHarm) {
	std::mt19937 rng(3);
	const std::vector<std::string> pieces = {"[", "]", "<", ">", ":", ".", "00", "12", "59", "60", "999", "offset", "ar", "+", "-", " ", "\n", "\r", "word", "\xE3\x80\x80", "é"};
	for (int round = 0; round < 20000; ++round) {
		std::string text;
		for (int n = (int)(rng() % 40); n > 0; --n) text += pieces[rng() % pieces.size()];
		const Lyrics l = parse_lyrics(text);
		double before = -1;
		for (const LyricLine& line : l.lines) {
			ASSERT_GE(line.at, before) << text;         // in the order they are sung
			before = line.at;
			ASSERT_TRUE(line.at >= 0 || line.at == -1) << text;
		}
		ASSERT_EQ(l.timed, !l.lines.empty() && l.lines.back().at >= 0) << text;
	}
}

TEST(Lyrics, AFileBesideTheMusic) {
	Place place("lyrics-beside");
	const std::string song = place.put("a song.flac", test_files::flac_tagged({{"TITLE", "A Song"}}));
	EXPECT_TRUE(lyrics_of(file(song)).empty());
	place.put("a song.txt", std::string("plain words\nin a text file\n"));
	Lyrics l = lyrics_of(file(song));
	EXPECT_FALSE(l.timed);
	EXPECT_EQ(l.from, "a song.txt");
	EXPECT_EQ(l.plain(), "plain words\nin a text file\n");
	place.put("a song.lrc", std::string("\xEF\xBB\xBF[00:01.00]words with times\n[00:04.00]in a file of their own\n"));
	l = lyrics_of(file(song));
	EXPECT_TRUE(l.timed);
	EXPECT_EQ(l.from, "a song.lrc");
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{1, "words with times"}, {4, "in a file of their own"}}));
	// Another song's words are not this one's, and a track of a file with many has none.
	EXPECT_TRUE(lyrics_of(file(place.put("another song.flac", test_files::flac_tagged({})))).empty());
	TrackRef part = file(song);
	part.subtrack = 0;
	EXPECT_TRUE(lyrics_of(part).empty());
	EXPECT_TRUE(lyrics_of(file((place.root / "nothing.flac").generic_string())).empty());
	EXPECT_TRUE(lyrics_of(file("")).empty());
}

TEST(Lyrics, AFileBesideTheMusicInAnOlderEncoding) {
	Place place("lyrics-old");
	const std::string song = place.put("chanson.flac", test_files::flac_tagged({}));
	place.put("chanson.lrc", std::string("[00:01.00]O\xF9 es-tu all\xE9\r\n[00:04.00]La for\xEAt enchant\xE9" "e\r\n"));
	EXPECT_EQ(lines_of(lyrics_of(file(song))), (std::vector<Line>{{1, "Où es-tu allé"}, {4, "La forêt enchantée"}}));
	// As Windows programs write "Unicode": two bytes a letter, a mark in front.
	const std::u16string wide = u"[00:02.00]静かな道\r\n[00:06.00]遠い海\r\n";
	std::string bytes = "\xFF\xFE";
	for (const char16_t unit : wide) {
		bytes += (char)(unit & 0xFF);
		bytes += (char)(unit >> 8);
	}
	place.put("chanson.lrc", bytes);
	EXPECT_EQ(lines_of(lyrics_of(file(song))), (std::vector<Line>{{2, "静かな道"}, {6, "遠い海"}}));
	// What is no text is no words.
	place.put("chanson.lrc", Bytes(3000, 0));
	EXPECT_TRUE(lyrics_of(file(song)).empty());
}

TEST(Lyrics, InTheTagsOfEveryKind) {
	Place place("lyrics-tags");
	// The comment block of FLAC and Ogg files, under the names taggers use.
	for (const char* key : {"LYRICS", "UNSYNCEDLYRICS", "UNSYNCED LYRICS", "lyrics"}) {
		const std::string song = place.put(std::string("flac-") + key + ".flac", test_files::flac_tagged({{"TITLE", "A Song"}, {key, "first\nsecond\n\nthird"}}));
		const Lyrics l = lyrics_of(file(song));
		EXPECT_EQ(l.plain(), "first\nsecond\n\nthird\n") << key;
		EXPECT_EQ(l.from, "the file's tags") << key;
		EXPECT_FALSE(l.timed);
		// It is the song's words, not a tag of no known kind.
		Tags tags;
		ASSERT_TRUE(read_tags(song, tags));
		EXPECT_TRUE(tags.other.empty()) << key;
	}
	// Words with times written into such a field.
	const std::string synced = place.put("synced.flac", test_files::flac_tagged({{"UNSYNCEDLYRICS", "plain ones"}, {"SYNCEDLYRICS", "[00:03.00]timed ones\n[00:06.00]as text"}}));
	EXPECT_EQ(lines_of(lyrics_of(file(synced))), (std::vector<Line>{{3, "timed ones"}, {6, "as text"}}));
	const std::string in_plain_field = place.put("inplain.flac", test_files::flac_tagged({{"LYRICS", "[00:03.00]timed ones\n[00:06.00]in the plain field"}}));
	EXPECT_TRUE(lyrics_of(file(in_plain_field)).timed);

	// ID3: the frame for plain words, with a description and without, in MP3 and in DSF.
	const std::string mp3 = place.put("plain.mp3", test_files::mp3_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"A Song"}), id3_words("", "sung\nwords")})));
	EXPECT_EQ(lyrics_of(file(mp3)).plain(), "sung\nwords\n");
	const std::string described = place.put("described.mp3", test_files::mp3_tagged(test_files::id3_tag({id3_words("from the booklet", "sung\nwords")})));
	EXPECT_EQ(lyrics_of(file(described)).plain(), "sung\nwords\n");
	Tags tags;
	ASSERT_TRUE(read_tags(described, tags));
	EXPECT_TRUE(tags.other.empty());
	const std::string dsf = place.put("plain.dsf", test_files::dsf_tagged(test_files::id3_tag({id3_words("", "sung\nin one bit")})));
	EXPECT_EQ(lyrics_of(file(dsf)).plain(), "sung\nin one bit\n");
}

TEST(Lyrics, Id3sFrameForWordsWithTimes) {
	Place place("lyrics-sylt");
	// A line a piece.
	const std::string by_lines = place.put("lines.mp3", test_files::mp3_tagged(test_files::id3_tag({id3_words("", "the plain ones"), id3_timed_words({{"first line", 1500}, {"second line", 4250}, {"third", 61000}})})));
	Lyrics l = lyrics_of(file(by_lines));
	EXPECT_TRUE(l.timed);
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{1.5, "first line"}, {4.25, "second line"}, {61, "third"}}));
	// A syllable a piece, the line breaks written into the pieces (at their start, or at their end).
	const std::string by_syllables = place.put("syllables.mp3", test_files::mp3_tagged(test_files::id3_tag(
	                                                                 {id3_timed_words({{"I ", 1000}, {"walk ", 1400}, {"home", 1900}, {"\nthrough ", 3000}, {"the ", 3300}, {"rain\n", 3600}, {"alone", 5000}})})));
	l = lyrics_of(file(by_syllables));
	EXPECT_EQ(lines_of(l), (std::vector<Line>{{1, "I walk home"}, {3, "through the rain"}, {5, "alone"}}));
	// Each syllable keeps its time: the times of single words; a line of one piece has none.
	EXPECT_TRUE(l.word_times);
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"I ", 1, 1.4}, {"walk ", 1.4, 1.9}, {"home", 1.9, 3}}));
	EXPECT_EQ(pieces_of(l.lines[1]), (std::vector<Piece>{{"through ", 3, 3.3}, {"the ", 3.3, 3.6}, {"rain", 3.6, 4.7}}));
	EXPECT_FALSE(l.lines[2].own_times);
	// Times counted in frames of the audio: 1152 samples each in such a file, at 44.1 kHz.
	const std::string in_frames = place.put("frames.mp3", test_files::mp3_tagged(test_files::id3_tag({id3_timed_words({{"at frame 100", 100}, {"at frame 1000", 1000}}, 1)})));
	l = lyrics_of(file(in_frames));
	ASSERT_EQ(l.lines.size(), 2u);
	EXPECT_NEAR(l.lines[0].at, 100 * 1152 / 44100.0, 0.001);
	EXPECT_NEAR(l.lines[1].at, 1000 * 1152 / 44100.0, 0.001);
	// In a file whose audio has no such frames, times in frames say nothing: the plain words then.
	const std::string no_frames = place.put("frames.dsf", test_files::dsf_tagged(test_files::id3_tag({id3_words("", "the plain ones"), id3_timed_words({{"at frame 100", 100}}, 1)})));
	EXPECT_EQ(lyrics_of(file(no_frames)).plain(), "the plain ones\n");
	// A frame of chords is not the words.
	const std::string chords = place.put("chords.mp3", test_files::mp3_tagged(test_files::id3_tag({id3_timed_words({{"Am", 1000}, {"F", 3000}}, 2, 5)})));
	EXPECT_TRUE(lyrics_of(file(chords)).empty());
}

TEST(Lyrics, WhichOnesAreTaken) {
	Place place("lyrics-which");
	// Words with times win over words without, wherever each is.
	const std::string song = place.put("song.flac", test_files::flac_tagged({{"LYRICS", "[00:02.00]timed, in the tags"}}));
	place.put("song.lrc", std::string("plain, in the file beside\n"));
	place.put("song.txt", std::string("plain, in the text file\n"));
	EXPECT_EQ(lyrics_of(file(song)).from, "the file's tags");
	// Both with times: the file beside the music, which is the easier one to put right.
	place.put("song.lrc", std::string("[00:02.50]timed, in the file beside\n"));
	EXPECT_EQ(lyrics_of(file(song)).from, "song.lrc");
	// None with times: the same order.
	const std::string plain = place.put("plain.flac", test_files::flac_tagged({{"LYRICS", "plain, in the tags"}}));
	place.put("plain.txt", std::string("plain, in the text file\n"));
	EXPECT_EQ(lyrics_of(file(plain)).from, "the file's tags");
	place.put("plain.lrc", std::string("plain, in the file beside\n"));
	EXPECT_EQ(lyrics_of(file(plain)).from, "plain.lrc");
}

TEST(Lyrics, TheTimesOfSingleWords) {
	// The "enhanced" form: a time before each word; the last word ends where singing it would take
	// (half a second and 0.15 s a letter) unless the next line comes first.
	Lyrics l = parse_lyrics("[00:12.00]<00:12.00>Some <00:12.50>words <00:13.10>here\n[00:15.00]next\n");
	ASSERT_EQ(l.lines.size(), 2u);
	EXPECT_TRUE(l.word_times);
	EXPECT_EQ(l.lines[0].text, "Some words here");
	EXPECT_TRUE(l.lines[0].own_times);
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"Some ", 12, 12.5}, {"words ", 12.5, 13.1}, {"here", 13.1, 14.2}}));
	// A line without times of words has its words spread over its time.
	EXPECT_FALSE(l.lines[1].own_times);
	EXPECT_EQ(pieces_of(l.lines[1]), (std::vector<Piece>{{"next", 15, 16.1}}));

	// The A2 form: spaces around the times, the last time the end of the last word; a breath
	// (a time with nothing behind it) ends the word before it early.
	l = parse_lyrics("[00:25.00] <00:25.00> Word <00:25.40> by <00:25.70> <00:26.00> word <00:26.30>\n");
	ASSERT_EQ(l.lines.size(), 1u);
	EXPECT_EQ(l.lines[0].text, "Word by word");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"Word ", 25, 25.4}, {"by ", 25.4, 25.7}, {"word", 26, 26.3}}));

	// Syllables, and what comes before the first time of a word: sung at the line's time.
	l = parse_lyrics("[01:00.00]Oh, <01:00.50>Hel<01:00.80>lo <01:01.20>world\n[01:05.00]\n[01:06.00]end");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"Oh, ", 60, 60.5}, {"Hel", 60.5, 60.8}, {"lo ", 60.8, 61.2}, {"world", 61.2, 62.45}}));
	EXPECT_TRUE(l.lines[1].pieces.empty());                      // a breath between verses has nothing to sing

	// A line sung twice has its words each time; an offset moves them with it; a line of word
	// times alone is sung at the first of them; a translation under a line is not sung.
	l = parse_lyrics("[offset:+500]\n[00:10.00][00:40.00]<00:10.00>la <00:10.60>la\nla la (translated)\n<00:20.00>only <00:20.40>words\n");
	ASSERT_EQ(l.lines.size(), 3u);
	EXPECT_EQ(l.lines[0].text, "la la\nla la (translated)");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"la ", 9.5, 10.1}, {"la", 10.1, 10.9}}));
	EXPECT_EQ(l.lines[1].at, 19.5);
	EXPECT_EQ(l.lines[1].text, "only words");
	EXPECT_EQ(pieces_of(l.lines[1]), (std::vector<Piece>{{"only ", 19.5, 19.9}, {"words", 19.9, 21.15}}));
	EXPECT_EQ(pieces_of(l.lines[2]), (std::vector<Piece>{{"la ", 39.5, 40.1}, {"la", 40.1, 40.9}}));

	// Times of words that go backwards, or lie before the line's own: never before the word before.
	l = parse_lyrics("[00:05.00]<00:04.00>early <00:06.00>b <00:05.50>c\n");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"early ", 5, 6}, {"b ", 6, 6}, {"c", 6, 6.65}}));
	// A last word whose time is after the next line's: it ends where it begins.
	l = parse_lyrics("[00:05.00]<00:05.00>a <00:09.00>b\n[00:06.00]c\n");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"a ", 5, 9}, {"b", 9, 9}}));
}

TEST(Lyrics, WordsSpreadOverTheirLine) {
	// By their letters, up to the next line where it comes before singing them would be over.
	Lyrics l = parse_lyrics("[00:10.00]one two three\n[00:12.00]x\n");
	EXPECT_FALSE(l.word_times);
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"one ", 10, 10.545}, {"two ", 10.545, 11.091}, {"three", 11.091, 12}}));
	// A long pause after a line: its words take as long as singing them would (0.5 + 0.15 s a letter).
	l = parse_lyrics("[00:10.00]one two\n[01:00.00]x\n");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"one ", 10, 10.7}, {"two", 10.7, 11.4}}));
	// Scripts written without spaces: each letter a piece that counts three.
	l = parse_lyrics("[00:20.00]東京の夜\n[00:21.00]Tokyo 夜 night\n[00:40.00]x\n");
	EXPECT_EQ(pieces_of(l.lines[0]), (std::vector<Piece>{{"東", 20, 20.25}, {"京", 20.25, 20.5}, {"の", 20.5, 20.75}, {"夜", 20.75, 21}}));
	ASSERT_EQ(l.lines[1].pieces.size(), 3u);
	EXPECT_EQ(l.lines[1].pieces[0].text, "Tokyo ");
	EXPECT_EQ(l.lines[1].pieces[1].text, "夜 ");
	EXPECT_EQ(l.lines[1].pieces[2].text, "night");
	EXPECT_NEAR(l.lines[1].pieces.back().to, 21 + 0.5 + 0.15 * 13, 1e-9);
	// Two lines at one time (the words and their translation) each have their own, to the next time.
	l = parse_lyrics("[00:05.00]the words\n[00:05.00]die Worte\n[00:06.00]next\n");
	EXPECT_NEAR(l.lines[0].pieces.back().to, 6, 1e-9);
	EXPECT_NEAR(l.lines[1].pieces.back().to, 6, 1e-9);
	// Plain words have no times and no pieces.
	l = parse_lyrics("just\nwords\n");
	EXPECT_TRUE(l.lines[0].pieces.empty());
}

TEST(Lyrics, TheTimesOfWordsComeBackAsTheyWere) {
	const Lyrics l = parse_lyrics("[00:12.00]<00:12.00>Some <00:12.50>words <00:13.10>here <00:13.90>\nEinige Worte\n[00:15.00]spread out\n");
	const std::string text = timed_text(l.lines);
	EXPECT_EQ(text, "[00:12.000]<00:12.000>Some <00:12.500>words <00:13.100>here<00:13.900>\nEinige Worte\n[00:15.000]spread out\n");
	const Lyrics back = parse_lyrics(text);
	ASSERT_EQ(back.lines.size(), l.lines.size());
	for (size_t i = 0; i < l.lines.size(); ++i) {
		EXPECT_EQ(back.lines[i].text, l.lines[i].text);
		EXPECT_EQ(back.lines[i].own_times, l.lines[i].own_times);
		EXPECT_EQ(pieces_of(back.lines[i]), pieces_of(l.lines[i]));
	}
}

TEST(Lyrics, ReadByAHelperTheyAreTheSame) {
	Place place("lyrics-helper");
	const std::string song = place.put("song.mp3", test_files::mp3_tagged(test_files::id3_tag({id3_timed_words({{"first line", 1500}, {"second line", 4250}})})));
	const Lyrics here = lyrics_of(file(song)), there = find_lyrics(file(song), ARIETTA_PROBE_PATH);
	// The times of single words come through too.
	place.put("words.mp3", test_files::mp3_tagged(test_files::id3_tag({})));
	place.put("words.lrc", std::string("[00:01.00]<00:01.00>one <00:01.50>two\n[00:03.00]spread out\n"));
	const Lyrics words_here = lyrics_of(file((place.root / "words.mp3").generic_string())), words_there = find_lyrics(file((place.root / "words.mp3").generic_string()), ARIETTA_PROBE_PATH);
	ASSERT_EQ(words_there.lines.size(), 2u);
	EXPECT_TRUE(words_there.word_times);
	for (size_t i = 0; i < 2; ++i) {
		EXPECT_EQ(words_there.lines[i].own_times, words_here.lines[i].own_times);
		EXPECT_EQ(pieces_of(words_there.lines[i]), pieces_of(words_here.lines[i]));
	}
	EXPECT_TRUE(there.timed);
	EXPECT_EQ(there.from, "the file's tags");
	EXPECT_EQ(lines_of(there), lines_of(here));
	EXPECT_EQ(lines_of(there), (std::vector<Line>{{1.5, "first line"}, {4.25, "second line"}}));
	// Nothing there, a file that is no audio, a track of a disc: no words, and no harm.
	EXPECT_TRUE(find_lyrics(file((place.root / "nothing.mp3").generic_string()), ARIETTA_PROBE_PATH).empty());
	EXPECT_TRUE(find_lyrics(file(place.put("noise.flac", Bytes(5000, 0x55))), ARIETTA_PROBE_PATH).empty());
	TrackRef part = file(song);
	part.subtrack = 2;
	EXPECT_TRUE(find_lyrics(part, ARIETTA_PROBE_PATH).empty());
	// Without a helper they are read here.
	EXPECT_EQ(lines_of(find_lyrics(file(song), (place.root / "no-such-program").generic_string())), lines_of(here));

	// As bytes and back; bytes that are no words are refused.
	Lyrics back;
	ASSERT_TRUE(unpack(pack(here), back));
	EXPECT_EQ(lines_of(back), lines_of(here));
	EXPECT_EQ(back.from, here.from);
	EXPECT_EQ(back.timed, here.timed);
	const std::string bytes = pack(here);
	for (size_t cut = 0; cut < bytes.size(); ++cut) EXPECT_FALSE(unpack(std::string_view(bytes).substr(0, cut), back)) << cut;
	std::mt19937 rng(9);
	for (int round = 0; round < 2000; ++round) {
		std::string damaged = bytes;
		damaged[4 + rng() % (damaged.size() - 4)] = (char)rng();
		unpack(damaged, back);                          // must not crash, whatever it says
	}
}

// A text that is no song is not made into one: every time in front of a line made a copy of the
// line, and every line a piece for each word, so one line behind 20,000 times with 800 KB of words
// (a file of 1 MiB beside the music, a tag, or an answer of the service the words are looked up
// at) asked for 16 GB, in the scan's helper and in the app. Beyond 20,000 lines or 4 MiB of words
// made, the text gives no lyrics; a line has 256 pieces at most (the rest is its last); and the
// end of each line's words is found in one pass, not by looking ahead from every line.
TEST(Lyrics, WhatIsNoSongIsNotMadeIntoOne) {
	const auto timed = [](const std::string& text) {
		const auto start = std::chrono::steady_clock::now();
		const Lyrics l = parse_lyrics(text);
		return std::pair{l, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()};
	};
	std::string many_times;
	for (int i = 0; i < 20000; ++i) many_times += "[00:00.00]";
	std::string words;
	while (words.size() < 800000) words += "a ";
	{
		const auto [l, seconds] = timed(many_times + words + "\n");
		EXPECT_LT(seconds, 1.0);
		EXPECT_TRUE(l.lines.empty());
	}
	{
		std::string lines;
		for (int i = 0; i < 80000; ++i) lines += "[00:00.00]x\n";
		const auto [l, seconds] = timed(lines);
		EXPECT_LT(seconds, 1.0);
		EXPECT_TRUE(l.lines.empty());
	}
	{
		// 10,000 lines at one time are words still: found at once.
		std::string lines;
		for (int i = 0; i < 10000; ++i) lines += "[00:01.00]la la\n";
		const auto [l, seconds] = timed(lines + "[00:05.00]end\n");
		EXPECT_LT(seconds, 1.0);
		ASSERT_EQ(l.lines.size(), 10001u);
		const Lyrics one = parse_lyrics("[00:01.00]la la\n[00:05.00]end\n");
		EXPECT_DOUBLE_EQ(l.lines[0].pieces.back().to, one.lines[0].pieces.back().to);
		EXPECT_DOUBLE_EQ(l.lines[9999].pieces.back().to, one.lines[0].pieces.back().to);
	}
	{
		// A line of a thousand words: 256 pieces, the last with the rest, the words all there.
		const auto [l, seconds] = timed("[00:01.00]" + std::string(words.substr(0, 2000)) + "\n");
		ASSERT_EQ(l.lines.size(), 1u);
		ASSERT_EQ(l.lines[0].pieces.size(), 256u);
		std::string again;
		for (const LyricPiece& p : l.lines[0].pieces) again += p.text;
		EXPECT_EQ(again, l.lines[0].text);
	}
}

