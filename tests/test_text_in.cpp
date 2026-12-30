// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Text from files of any age (engine/text_in.h): what it is written in is found out, and what
// comes out is UTF-8. The texts are made up.
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "engine/cue.h"
#include "engine/m3u.h"
#include "engine/text_in.h"

using namespace arietta;

namespace {

// Made-up lines, written out in old encodings with Python's codecs (tools: none kept; the texts are below as UTF-8).
struct OldText {
	const char* what;
	std::string bytes;
	std::string utf8;
};
const OldText kWestern[] = {
	{"French",
	 "[00:00.00]Je marche dans la rue tranquille\x0A" "[00:15.00]o\xF9" " brillent les lumi\xE8" "res de la nuit\x0A"
	 "[00:30.00]\xE0" " propos de la mer tr\xE8" "s \xE9" "loign\xE9" "e\x0A" "[00:45.00]la cr\xE8" "me de la for\xEA"
	 "t, \xE7" "a va \xEA" "tre l'\xE9" "t\xE9" "\x0A",
	 "[00:00.00]Je marche dans la rue tranquille\n"
	 "[00:15.00]où brillent les lumières de la nuit\n"
	 "[00:30.00]à propos de la mer très éloignée\n"
	 "[00:45.00]la crème de la forêt, ça va être l'été\n"},
	{"Spanish",
	 "[00:00.00]Ma\xF1" "ana por la ma\xF1" "ana\x0A" "[00:15.00]cantar\xE9" " una canci\xF3" "n\x0A" "[00:30.00]par"
	 "a el ni\xF1" "o que so\xF1" "\xF3" "\x0A" "[00:45.00]\xBF" "d\xF3" "nde est\xE1" "s, se\xF1" "or\x3F" "\x0A",
	 "[00:00.00]Mañana por la mañana\n"
	 "[00:15.00]cantaré una canción\n"
	 "[00:30.00]para el niño que soñó\n"
	 "[00:45.00]¿dónde estás, señor?\n"},
	{"Italian",
	 "[00:00.00]perch\xE9" " il mare \xE8" " lontano\x0A" "[00:15.00]cos\xEC" " lontano dalla citt\xE0" "\x0A" "[00:"
	 "30.00]la libert\xE0" " \xE8" " pi\xF9" " bella\x0A" "[00:45.00]caff\xE8" " e virt\xF9" "\x0A",
	 "[00:00.00]perché il mare è lontano\n"
	 "[00:15.00]così lontano dalla città\n"
	 "[00:30.00]la libertà è più bella\n"
	 "[00:45.00]caffè e virtù\n"},
	{"Dutch",
	 "[00:00.00]over de zee, zee\xEB" "n ver weg\x0A" "[00:15.00]de co\xF6" "peratie is ge\xEB" "indigd\x0A" "[00:30"
	 ".00]\xE9" "\xE9" "n lied voor jou\x0A" "[00:45.00]ge\xEF" "nspireerd door jou\x0A",
	 "[00:00.00]over de zee, zeeën ver weg\n"
	 "[00:15.00]de coöperatie is geëindigd\n"
	 "[00:30.00]één lied voor jou\n"
	 "[00:45.00]geïnspireerd door jou\n"},
	{"English with typographic signs",
	 "[00:00.00]I don\x92" "t know where you\x92" "re going\x0A" "[00:15.00]but I\x92" "ll follow \x97" " always\x0A"
	 "[00:30.00]\x93" "stay,\x94" " she said\x0A" "[00:45.00]and the night went on\x85" "\x0A",
	 "[00:00.00]I don’t know where you’re going\n"
	 "[00:15.00]but I’ll follow — always\n"
	 "[00:30.00]“stay,” she said\n"
	 "[00:45.00]and the night went on…\n"},
	{"German",
	 "[00:00.00]\xDC" "ber den D\xE4" "chern der Stadt\x0A" "[00:15.00]h\xF6" "r ich die Glocken l\xE4" "uten\x0A"
	 "[00:30.00]und tr\xE4" "ume s\xFC" "\xDF" " von dir\x0A",
	 "[00:00.00]Über den Dächern der Stadt\n"
	 "[00:15.00]hör ich die Glocken läuten\n"
	 "[00:30.00]und träume süß von dir\n"},
	{"Danish",
	 "[00:00.00]Jeg g\xE5" "r p\xE5" " en stille gade\x0A" "[00:15.00]en sang til dig om \xF8" "en\x0A" "[00:30.00]r"
	 "\xF8" "dgr\xF8" "d med fl\xF8" "de\x0A",
	 "[00:00.00]Jeg går på en stille gade\n"
	 "[00:15.00]en sang til dig om øen\n"
	 "[00:30.00]rødgrød med fløde\n"},
	{"one word of a sheet",
	 "PERFORMER \x22" "Band\x22" "\x0A" "TITLE \x22" "Record\x22" "\x0A" "FILE \x22" "album.flac\x22" " WAVE\x0A" " "
	 " TRACK 01 AUDIO\x0A" "    TITLE \x22" "Cr\xE9" "\xE9" "e\x22" "\x0A" "    INDEX 01 00:00:00\x0A" "  TRACK 02 A"
	 "UDIO\x0A" "    TITLE \x22" "Se\xF1" "or \xD1" "and\xFA" "\x22" "\x0A" "    INDEX 01 03:12:40\x0A",
	 "PERFORMER \"Band\"\n"
	 "TITLE \"Record\"\n"
	 "FILE \"album.flac\" WAVE\n"
	 "  TRACK 01 AUDIO\n"
	 "    TITLE \"Créée\"\n"
	 "    INDEX 01 00:00:00\n"
	 "  TRACK 02 AUDIO\n"
	 "    TITLE \"Señor Ñandú\"\n"
	 "    INDEX 01 03:12:40\n"},
};
#if ARIETTA_HAVE_UCHARDET
const OldText kOther[] = {
	{"Chinese lyrics, GBK",
	 "[00:00.00]\xCE" "\xD2" "\xD7" "\xDF" "\xD4" "\xDA" "\xB0" "\xB2" "\xBE" "\xB2" "\xB5" "\xC4" "\xBD" "\xD6" "\xC9"
	 "\xCF" "\x0A" "[00:15.00]\xD2" "\xB9" "\xCD" "\xED" "\xB5" "\xC4" "\xB5" "\xC6" "\xB9" "\xE2" "\xD5" "\xD5" "\xD7"
	 "\xC5" "\xCE" "\xD2" "\x0A" "[00:30.00]\xCE" "\xD2" "\xCE" "\xAA" "\xC4" "\xE3" "\xB3" "\xAA" "\xD2" "\xBB" "\xCA"
	 "\xD7" "\xB8" "\xE8" "\x0A" "[00:45.00]\xB9" "\xD8" "\xD3" "\xDA" "\xD4" "\xB6" "\xB7" "\xBD" "\xB5" "\xC4" "\xB4"
	 "\xF3" "\xBA" "\xA3" "\x0A",
	 "[00:00.00]我走在安静的街上\n"
	 "[00:15.00]夜晚的灯光照着我\n"
	 "[00:30.00]我为你唱一首歌\n"
	 "[00:45.00]关于远方的大海\n"},
	{"Chinese sheet, GBK",
	 "PERFORMER \x22" "\xB0" "\xB2" "\xBE" "\xB2" "\xB5" "\xC4" "\xC9" "\xF9" "\xD2" "\xF4" "\x22" "\x0A" "TITLE \x22"
	 "\xBA" "\xD3" "\xB1" "\xDF" "\xB5" "\xC4" "\xB8" "\xE8" "\x22" "\x0A" "FILE \x22" "album.flac\x22" " WAVE\x0A"
	 "  TRACK 01 AUDIO\x0A" "    TITLE \x22" "\xD4" "\xE7" "\xB3" "\xBF" "\x22" "\x0A" "    INDEX 01 00:00:00\x0A"
	 "  TRACK 02 AUDIO\x0A" "    TITLE \x22" "\xCD" "\xED" "\xC9" "\xCF" "\xB5" "\xC4" "\xB9" "\xE2" "\x22" "\x0A"
	 "    INDEX 01 03:12:40\x0A",
	 "PERFORMER \"安静的声音\"\n"
	 "TITLE \"河边的歌\"\n"
	 "FILE \"album.flac\" WAVE\n"
	 "  TRACK 01 AUDIO\n"
	 "    TITLE \"早晨\"\n"
	 "    INDEX 01 00:00:00\n"
	 "  TRACK 02 AUDIO\n"
	 "    TITLE \"晚上的光\"\n"
	 "    INDEX 01 03:12:40\n"},
	{"Chinese lyrics, Big5",
	 "[00:00.00]\xA7" "\xDA" "\xA8" "\xAB" "\xA6" "b\xA6" "w\xC0" "R\xAA" "\xBA" "\xB5" "\xF3" "\xA4" "W\x0A" "[00:1"
	 "5.00]\xA9" "]\xB1" "\xDF" "\xAA" "\xBA" "\xBF" "O\xA5" "\xFA" "\xB7" "\xD3" "\xB5" "\xDB" "\xA7" "\xDA" "\x0A"
	 "[00:30.00]\xA7" "\xDA" "\xAC" "\xB0" "\xA7" "A\xB0" "\xDB" "\xA4" "@\xAD" "\xBA" "\xBA" "q\x0A" "[00:45.00]\xC3"
	 "\xF6" "\xA9" "\xF3" "\xBB" "\xB7" "\xA4" "\xE8" "\xAA" "\xBA" "\xA4" "j\xAE" "\xFC" "\x0A",
	 "[00:00.00]我走在安靜的街上\n"
	 "[00:15.00]夜晚的燈光照著我\n"
	 "[00:30.00]我為你唱一首歌\n"
	 "[00:45.00]關於遠方的大海\n"},
	{"Japanese lyrics, Shift-JIS",
	 "[00:00.00]\x90" "\xC3" "\x82" "\xA9" "\x82" "\xC8" "\x93" "\xB9" "\x82" "\xF0" "\x95" "\xE0" "\x82" "\xA2" "\x82"
	 "\xC4" "\x82" "\xA2" "\x82" "\xE9" "\x0A" "[00:15.00]\x96" "\xE9" "\x82" "\xCC" "\x96" "\xBE" "\x82" "\xA9" "\x82"
	 "\xE8" "\x82" "\xAA" "\x8E" "\x84" "\x82" "\xF0" "\x8F" "\xC6" "\x82" "\xE7" "\x82" "\xB7" "\x0A" "[00:30.00]\x82"
	 "\xA0" "\x82" "\xC8" "\x82" "\xBD" "\x82" "\xCC" "\x82" "\xBD" "\x82" "\xDF" "\x82" "\xC9" "\x89" "\xCC" "\x82"
	 "\xF0" "\x89" "\xCC" "\x82" "\xA4" "\x0A" "[00:45.00]\x89" "\x93" "\x82" "\xA2" "\x8A" "C\x82" "\xC9" "\x82" "\xC2"
	 "\x82" "\xA2" "\x82" "\xC4" "\x0A",
	 "[00:00.00]静かな道を歩いている\n"
	 "[00:15.00]夜の明かりが私を照らす\n"
	 "[00:30.00]あなたのために歌を歌う\n"
	 "[00:45.00]遠い海について\n"},
	{"Japanese sheet, Shift-JIS",
	 "PERFORMER \x22" "\x90" "\xC3" "\x82" "\xA9" "\x82" "\xC8" "\x90" "\xBA" "\x22" "\x0A" "TITLE \x22" "\x90" "\xEC"
	 "\x95" "\xD3" "\x82" "\xCC" "\x89" "\xCC" "\x22" "\x0A" "FILE \x22" "album.flac\x22" " WAVE\x0A" "  TRACK 01 AU"
	 "DIO\x0A" "    TITLE \x22" "\x92" "\xA9" "\x22" "\x0A" "    INDEX 01 00:00:00\x0A" "  TRACK 02 AUDIO\x0A" "    "
	 "TITLE \x22" "\x97" "[\x95" "\xFB" "\x82" "\xCC" "\x8C" "\xF5" "\x22" "\x0A" "    INDEX 01 03:12:40\x0A",
	 "PERFORMER \"静かな声\"\n"
	 "TITLE \"川辺の歌\"\n"
	 "FILE \"album.flac\" WAVE\n"
	 "  TRACK 01 AUDIO\n"
	 "    TITLE \"朝\"\n"
	 "    INDEX 01 00:00:00\n"
	 "  TRACK 02 AUDIO\n"
	 "    TITLE \"夕方の光\"\n"
	 "    INDEX 01 03:12:40\n"},
	{"Korean lyrics, EUC-KR",
	 "[00:00.00]\xC1" "\xB6" "\xBF" "\xEB" "\xC7" "\xD1" " \xB1" "\xE6" "\xC0" "\xBB" " \xB0" "\xC8" "\xB0" "\xED"
	 " \xC0" "\xD6" "\xBE" "\xEE" "\xBF" "\xE4" "\x0A" "[00:15.00]\xB9" "\xE3" "\xC0" "\xC7" " \xBA" "\xD2" "\xBA"
	 "\xFB" "\xC0" "\xCC" " \xB3" "\xAA" "\xB8" "\xA6" " \xBA" "\xF1" "\xC3" "\xDF" "\xB0" "\xED" "\x0A" "[00:30.00]"
	 "\xB4" "\xE7" "\xBD" "\xC5" "\xC0" "\xBB" " \xC0" "\xA7" "\xC7" "\xD8" " \xB3" "\xEB" "\xB7" "\xA1" "\xB8" "\xA6"
	 " \xBA" "\xD2" "\xB7" "\xAF" "\xBF" "\xE4" "\x0A" "[00:45.00]\xB8" "\xD5" " \xB9" "\xD9" "\xB4" "\xD9" "\xBF"
	 "\xA1" " \xB4" "\xEB" "\xC7" "\xCF" "\xBF" "\xA9" "\x0A",
	 "[00:00.00]조용한 길을 걷고 있어요\n"
	 "[00:15.00]밤의 불빛이 나를 비추고\n"
	 "[00:30.00]당신을 위해 노래를 불러요\n"
	 "[00:45.00]먼 바다에 대하여\n"},
	{"Russian lyrics, Windows-1251",
	 "[00:00.00]\xDF" " \xE8" "\xE4" "\xF3" " \xEF" "\xEE" " \xF2" "\xE8" "\xF5" "\xEE" "\xE9" " \xF3" "\xEB" "\xE8"
	 "\xF6" "\xE5" "\x0A" "[00:15.00]\xE3" "\xE4" "\xE5" " \xE3" "\xEE" "\xF0" "\xFF" "\xF2" " \xED" "\xEE" "\xF7"
	 "\xED" "\xFB" "\xE5" " \xF4" "\xEE" "\xED" "\xE0" "\xF0" "\xE8" "\x0A" "[00:30.00]\xE8" " \xEF" "\xEE" "\xFE"
	 " \xF2" "\xE5" "\xE1" "\xE5" " \xEE" " \xEC" "\xEE" "\xF0" "\xE5" "\x0A" "[00:45.00]\xF7" "\xF2" "\xEE" " \xF8"
	 "\xF3" "\xEC" "\xE8" "\xF2" " \xE2" "\xE4" "\xE0" "\xEB" "\xE8" "\x0A",
	 "[00:00.00]Я иду по тихой улице\n"
	 "[00:15.00]где горят ночные фонари\n"
	 "[00:30.00]и пою тебе о море\n"
	 "[00:45.00]что шумит вдали\n"},
	{"Russian sheet, Windows-1251",
	 "PERFORMER \x22" "\xD2" "\xE8" "\xF5" "\xE8" "\xE5" " \xC3" "\xEE" "\xEB" "\xEE" "\xF1" "\xE0" "\x22" "\x0A" "T"
	 "ITLE \x22" "\xCF" "\xE5" "\xF1" "\xED" "\xE8" " \xF3" " \xF0" "\xE5" "\xEA" "\xE8" "\x22" "\x0A" "FILE \x22"
	 "album.flac\x22" " WAVE\x0A" "  TRACK 01 AUDIO\x0A" "    TITLE \x22" "\xD3" "\xF2" "\xF0" "\xEE" "\x22" "\x0A"
	 "    INDEX 01 00:00:00\x0A" "  TRACK 02 AUDIO\x0A" "    TITLE \x22" "\xC2" "\xE5" "\xF7" "\xE5" "\xF0" "\xED"
	 "\xE8" "\xE9" " \xF1" "\xE2" "\xE5" "\xF2" "\x22" "\x0A" "    INDEX 01 03:12:40\x0A",
	 "PERFORMER \"Тихие Голоса\"\n"
	 "TITLE \"Песни у реки\"\n"
	 "FILE \"album.flac\" WAVE\n"
	 "  TRACK 01 AUDIO\n"
	 "    TITLE \"Утро\"\n"
	 "    INDEX 01 00:00:00\n"
	 "  TRACK 02 AUDIO\n"
	 "    TITLE \"Вечерний свет\"\n"
	 "    INDEX 01 03:12:40\n"},
	{"Russian sheet, KOI8-R",
	 "PERFORMER \x22" "\xF4" "\xC9" "\xC8" "\xC9" "\xC5" " \xE7" "\xCF" "\xCC" "\xCF" "\xD3" "\xC1" "\x22" "\x0A" "T"
	 "ITLE \x22" "\xF0" "\xC5" "\xD3" "\xCE" "\xC9" " \xD5" " \xD2" "\xC5" "\xCB" "\xC9" "\x22" "\x0A" "FILE \x22"
	 "album.flac\x22" " WAVE\x0A" "  TRACK 01 AUDIO\x0A" "    TITLE \x22" "\xF5" "\xD4" "\xD2" "\xCF" "\x22" "\x0A"
	 "    INDEX 01 00:00:00\x0A" "  TRACK 02 AUDIO\x0A" "    TITLE \x22" "\xF7" "\xC5" "\xDE" "\xC5" "\xD2" "\xCE"
	 "\xC9" "\xCA" " \xD3" "\xD7" "\xC5" "\xD4" "\x22" "\x0A" "    INDEX 01 03:12:40\x0A",
	 "PERFORMER \"Тихие Голоса\"\n"
	 "TITLE \"Песни у реки\"\n"
	 "FILE \"album.flac\" WAVE\n"
	 "  TRACK 01 AUDIO\n"
	 "    TITLE \"Утро\"\n"
	 "    INDEX 01 00:00:00\n"
	 "  TRACK 02 AUDIO\n"
	 "    TITLE \"Вечерний свет\"\n"
	 "    INDEX 01 03:12:40\n"},
	{"Greek lyrics, Windows-1253",
	 "[00:00.00]\xD0" "\xE5" "\xF1" "\xF0" "\xE1" "\xF4" "\xFE" " \xF3" "\xF4" "\xEF" "\xED" " \xDE" "\xF3" "\xF5"
	 "\xF7" "\xEF" " \xE4" "\xF1" "\xFC" "\xEC" "\xEF" "\x0A" "[00:15.00]\xEA" "\xE1" "\xE9" " \xF4" "\xF1" "\xE1"
	 "\xE3" "\xEF" "\xF5" "\xE4" "\xFE" " \xE3" "\xE9" "\xE1" " \xF4" "\xE7" " \xE8" "\xDC" "\xEB" "\xE1" "\xF3" "\xF3"
	 "\xE1" "\x0A" "[00:30.00]\xF0" "\xEF" "\xF5" " \xE1" "\xEA" "\xEF" "\xFD" "\xE3" "\xE5" "\xF4" "\xE1" "\xE9" " "
	 "\xEC" "\xE1" "\xEA" "\xF1" "\xE9" "\xDC" "\x0A",
	 "[00:00.00]Περπατώ στον ήσυχο δρόμο\n"
	 "[00:15.00]και τραγουδώ για τη θάλασσα\n"
	 "[00:30.00]που ακούγεται μακριά\n"},
};
#endif

std::string utf16(const std::u16string& text, bool big, bool mark) {
	std::string out;
	const auto put = [&](char16_t unit) {
		const char low = (char)(unit & 0xFF), high = (char)(unit >> 8);
		out += big ? high : low;
		out += big ? low : high;
	};
	if (mark) put(0xFEFF);
	for (const char16_t unit : text) put(unit);
	return out;
}

}  // namespace

TEST(TextIn, WhatIsUtf8StaysAsItIs) {
	const std::string text = "Čežnja – 静かな声 – Тихие голоса\n";
	EXPECT_EQ(text_to_utf8(text), text);
	EXPECT_EQ(text_to_utf8("\xEF\xBB\xBF" + text), text);                // the mark some programs put in front
	EXPECT_EQ(text_to_utf8(""), "");
	EXPECT_EQ(text_to_utf8("plain"), "plain");
}

// Only well-formed UTF-8 is taken as it is: overlong forms (another way of writing "/" or "A"),
// halves of UTF-16 pairs and numbers beyond Unicode are no text of that kind, and go the way of
// any other text that is not UTF-8. Until 2026-12-11 only the lead byte's length and the bytes
// after it were looked at (the readers' second pass of the audit of 2026-12-11).
TEST(TextIn, OnlyWellFormedUtf8IsTakenAsItIs) {
	for (const char* bad : {"\xC0\x80", "\xC1\x81", "\xE0\x80\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80"})
		EXPECT_FALSE(valid_utf8(bad)) << ::testing::PrintToString(std::string(bad));
	for (const char* good : {"\xF4\x8F\xBF\xBF", "\xED\x9F\xBF", "\xC2\x80", "\xE0\xA0\x80", "\xF0\x90\x80\x80", "plain"})
		EXPECT_TRUE(valid_utf8(good)) << ::testing::PrintToString(std::string(good));
	EXPECT_TRUE(valid_utf8(text_to_utf8("caf\xC1\x81")));
}

TEST(TextIn, Utf16InEitherOrderWithItsMarkOrWithout) {
	// With a sign outside the first sixty thousand (a clef), which takes two units.
	const std::u16string text = u"TITLE \"Čežnja \U0001D11E 静かな声\"\r\nFILE \"a.flac\" WAVE\r\n";
	const std::string expected = "TITLE \"Čežnja \xF0\x9D\x84\x9E 静かな声\"\r\nFILE \"a.flac\" WAVE\r\n";
	EXPECT_EQ(text_to_utf8(utf16(text, false, true)), expected);
	EXPECT_EQ(text_to_utf8(utf16(text, true, true)), expected);
	// Without a mark it is known by the zeros in every other byte, which Latin text has.
	const std::u16string latin = u"PERFORMER \"The Quiet Voices\"\r\nTITLE \"Songs by the River\"\r\n";
	const std::string latin8 = "PERFORMER \"The Quiet Voices\"\r\nTITLE \"Songs by the River\"\r\n";
	EXPECT_EQ(text_to_utf8(utf16(latin, false, false)), latin8);
	EXPECT_EQ(text_to_utf8(utf16(latin, true, false)), latin8);
	// Half a pair on its own is not a letter, and does no harm.
	const std::string broken = utf16(u"ab", false, true) + std::string("\x00\xD8", 2) + utf16(u"c", false, false);
	const std::string out = text_to_utf8(broken);
	EXPECT_TRUE(valid_utf8(out));
	EXPECT_EQ(out, "ab\xEF\xBF\xBD" "c");
}

TEST(TextIn, WesternTextIsReadAsWesternWhateverADetectorWouldSay) {
	// Among them the ones a detector of encodings takes for Central European or for an old
	// Mac's (see text_in.h): they are read as they were before there was one.
	for (const OldText& sample : kWestern) EXPECT_EQ(text_to_utf8(sample.bytes), sample.utf8) << sample.what;
	// The signs between 0x80 and 0x9F are those of the Windows code page.
	EXPECT_EQ(text_to_utf8("Caf\xE9 \x96 \x93" "f\xEAte\x94 \x80 5"), "Café – “fête” € 5");
	EXPECT_EQ(western_to_utf8("\xDC" "ber"), "Über");
}

// UTF-8 with a fault in it stays UTF-8: a name of another code page among many, a text cut in its last
// letter, a sign written as its two halves.
TEST(TextIn, AFaultInUtf8IsNotTheWholeText) {
	std::string list;
	for (int i = 0; i < 12; ++i) list += "/music/Bj\xC3\xB6rk/J\xC3\xB3ga " + std::to_string(i) + ".mp3\n";
	EXPECT_EQ(text_to_utf8(list + "/music/Caf\xE9.mp3\n"), list + "/music/Caf\xC3\xA9.mp3\n");
	EXPECT_EQ(text_to_utf8("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1"), "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5");
	EXPECT_EQ(text_to_utf8("Gl\xC3\xBC" "ck \xED\xA0\xBD\xED\xB8\x80!"), "Gl\xC3\xBC" "ck \xF0\x9F\x98\x80!");
	EXPECT_EQ(text_to_utf8("\xEF\xBB\xBFna\xC3\xAFve caf\xC3"), "na\xC3\xAFve caf");      // its mark says what it is
}

#if ARIETTA_HAVE_UCHARDET
TEST(TextIn, OtherScriptsAreFoundOut) {
	for (const OldText& sample : kOther) EXPECT_EQ(text_to_utf8(sample.bytes), sample.utf8) << sample.what;
}

TEST(TextIn, ASheetInAnOldJapaneseEncodingNamesItsTracksAndItsFile) {
	const OldText* sheet_text = nullptr;
	for (const OldText& sample : kOther)
		if (std::string(sample.what) == "Japanese sheet, Shift-JIS") sheet_text = &sample;
	ASSERT_NE(sheet_text, nullptr);
	CueSheet sheet;
	ASSERT_TRUE(parse_cue(sheet_text->bytes, "/music/album", sheet));
	EXPECT_EQ(sheet.performer, "静かな声");
	EXPECT_EQ(sheet.title, "川辺の歌");
	ASSERT_EQ(sheet.tracks.size(), 2u);
	EXPECT_EQ(sheet.tracks[0].title, "朝");
	EXPECT_EQ(sheet.tracks[1].title, "夕方の光");
}
#endif

TEST(TextIn, ASheetAndAPlaylistInTheWesternCodePage) {
	CueSheet sheet;
	ASSERT_TRUE(parse_cue("PERFORMER \"Les \xC9l\xE8ves\"\nTITLE \"\xC9t\xE9\"\nFILE \"\xE9t\xE9.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"O\xF9 es-tu\"\nINDEX 01 00:00:00\n"
	                      "TRACK 02 AUDIO\nTITLE \"La for\xEAt\"\nINDEX 01 03:00:00\n",
	                      "/music/album", sheet));
	EXPECT_EQ(sheet.performer, "Les Élèves");
	EXPECT_EQ(sheet.title, "Été");
	ASSERT_EQ(sheet.tracks.size(), 2u);
	EXPECT_EQ(sheet.tracks[0].title, "Où es-tu");
	// The file is named as files are named on a disk of today.
	EXPECT_EQ(sheet.tracks[0].file, "/music/album/été.flac");
	const PlaylistFile list = parse_m3u("#EXTM3U\n#EXTINF:100,Les \xC9l\xE8ves - \xC9t\xE9\n\xE9t\xE9.flac\n", "/music/album");
	ASSERT_EQ(list.entries.size(), 1u);
	EXPECT_EQ(list.entries[0].ref.path, "/music/album/été.flac");
}

// A playlist and a sheet in the Central European code page, which no detector tells from the
// Western one for certain: the files they name do. (Made-up names; the bytes are what a
// Windows program of that part of the world writes.)
TEST(TextIn, TheFilesATextNamesSayWhatItIsWrittenIn) {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("arietta-text-in-" + std::to_string(std::random_device{}()));
	fs::create_directories(dir);
	const auto touch = [&](const std::string& name) {
		std::FILE* f = std::fopen((dir / name).generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fclose(f);
	};
	const std::string list = "#EXTM3U\n#EXTINF:200,\x8A" "areni \xD0" "aci - \xC8" "ekam te\n01 - \xC8" "ekam te.flac\n#EXTINF:180,\x8A" "areni \xD0" "aci - No\xE6" " u \x9E" "utom\n02 - No\xE6" " u \x9E" "utom.flac\n#EXTINF:210,\x8A" "areni \xD0" "aci - Ku\xE6" "a\n03 - Ku\xE6" "a.flac\n";
	const std::string sheet_text = "PERFORMER \"\x8A" "areni \xD0" "aci\"\nTITLE \"Pjesme za ki\x9A" "u\"\nFILE \"01 - \xC8" "ekam te.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"\xC8" "ekam te\"\n    INDEX 01 00:00:00\nFILE \"02 - No\xE6" " u \x9E" "utom.wav\" WAVE\n  TRACK 02 AUDIO\n    TITLE \"No\xE6" " u \x9E" "utom\"\n    INDEX 01 00:00:00\n";
	const std::string russian = "#EXTM3U\n01 - \xF5" "\xD4" "\xD2" "\xCF" ".flac\n02 - \xF7" "\xC5" "\xDE" "\xC5" "\xD2" "\xCE" "\xC9" "\xCA" " \xD3" "\xD7" "\xC5" "\xD4" ".flac\n";

	// The files are not there: nothing says more than "Western", and that is how it is read (as it always was).
	PlaylistFile read = parse_m3u(list, dir.generic_string());
	ASSERT_EQ(read.entries.size(), 3u);
	EXPECT_EQ(read.entries[0].ref.path, (dir / "01 - \xC3\x88""ekam te.flac").generic_string());
	EXPECT_EQ(read.entries[0].title, "\xC5\xA0""areni \xC3\x90""aci - \xC3\x88""ekam te");

	// They are there, under the names a disk of today gives them: the code page is known by that.
	for (const char* name : {"01 - Čekam te.flac", "02 - Noć u žutom.flac", "03 - Kuća.flac"}) touch(name);
	read = parse_m3u(list, dir.generic_string());
	ASSERT_EQ(read.entries.size(), 3u);
	EXPECT_EQ(read.entries[0].ref.path, (dir / "01 - Čekam te.flac").generic_string());
	EXPECT_EQ(read.entries[1].ref.path, (dir / "02 - Noć u žutom.flac").generic_string());
	EXPECT_EQ(read.entries[2].ref.path, (dir / "03 - Kuća.flac").generic_string());
	EXPECT_EQ(read.entries[0].title, "Šareni Đaci - Čekam te");     // and with it everything else the file says

	// The sheet names WAV files, as it was written before they were made into FLAC: both are seen through.
	CueSheet sheet;
	ASSERT_TRUE(parse_cue(sheet_text, dir.generic_string(), sheet));
	EXPECT_EQ(sheet.performer, "Šareni Đaci");
	EXPECT_EQ(sheet.title, "Pjesme za kišu");
	ASSERT_EQ(sheet.tracks.size(), 2u);
	EXPECT_EQ(sheet.tracks[0].title, "Čekam te");
	EXPECT_EQ(sheet.tracks[0].file, (dir / "01 - Čekam te.flac").generic_string());
	EXPECT_EQ(sheet.tracks[1].file, (dir / "02 - Noć u žutom.flac").generic_string());

	// One of three files is enough to know by; and a code page of another system (KOI8-R) is found the same way.
	fs::remove(dir / "01 - Čekam te.flac");
	fs::remove(dir / "03 - Kuća.flac");
	read = parse_m3u(list, dir.generic_string());
	EXPECT_EQ(read.entries[2].ref.path, (dir / "03 - Kuća.flac").generic_string());
	touch("02 - Вечерний свет.flac");
	read = parse_m3u(russian, dir.generic_string());
	ASSERT_EQ(read.entries.size(), 2u);
	EXPECT_EQ(read.entries[0].ref.path, (dir / "01 - Утро.flac").generic_string());
	EXPECT_EQ(read.entries[1].ref.path, (dir / "02 - Вечерний свет.flac").generic_string());

	// A Western list whose files are there stays what it is, whatever else could be made of its bytes.
	touch("\xC3\xA9t\xC3\xA9.flac");
	read = parse_m3u("\xE9t\xE9.flac\nma\xF1""ana.flac\n", dir.generic_string());
	ASSERT_EQ(read.entries.size(), 2u);
	EXPECT_EQ(read.entries[0].ref.path, (dir / "été.flac").generic_string());
	EXPECT_EQ(read.entries[1].ref.path, (dir / "mañana.flac").generic_string());
	fs::remove_all(dir);
}

// Letters of two bytes from the code pages of the East may be UTF-8 by chance, all of them or all but one: where the
// files are there under another reading, that is the one.
TEST(TextIn, WhatIsUtf8ByChanceIsSettledByTheFiles) {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("arietta-text-in-" + std::to_string(std::random_device{}()));
	fs::create_directories(dir);
	const std::string evening = "\xC9\xBD\xCB\xAE\xD2\xB9\xC9\xAB", sky = "\xCC\xEC";     // "山水夜色" and "天" in GBK
	std::vector<std::string> names;
	std::string chance;
	for (int i = 1; i <= 5; ++i) {
		names.push_back(std::to_string(i) + " 山水夜色.wav");
		chance += std::to_string(i) + " " + evening + ".wav\n";
	}
	names.push_back("天.wav");
	for (const std::string& name : names) std::ofstream(dir / fs::path(std::u8string(name.begin(), name.end()))) << "x";
	const std::string mended = chance + sky + ".wav\n";
	for (const std::string& list : {chance, mended}) {
		const PlaylistFile read = parse_m3u(list, dir.generic_string());
		ASSERT_EQ(read.entries.size(), list == chance ? 5u : 6u);
		for (size_t i = 0; i < read.entries.size(); ++i) EXPECT_EQ(read.entries[i].ref.path, dir.generic_string() + "/" + names[i]);
	}
	// Real UTF-8 stays what it is, its files there or not, and so does UTF-8 with one fault in it.
	for (const std::string& list : {std::string("Šareni Đaci.wav\nČekam te.wav\n"), std::string("Šareni Đaci.wav\nČekam te, noć i žuta ćuprija šuti, čežnja đačka.wav\ncaf\xE9.wav\n")}) {
		const PlaylistFile read = parse_m3u(list, dir.generic_string());
		ASSERT_GE(read.entries.size(), 2u);
		EXPECT_EQ(read.entries[0].ref.path, dir.generic_string() + "/Šareni Đaci.wav");
		if (read.entries.size() == 3) EXPECT_EQ(read.entries[2].ref.path, dir.generic_string() + "/café.wav");
	}
	fs::remove_all(dir);
}

// Only the names that can tell are looked for: among thousands in plain letters, in a folder whose own name is not,
// the few with others. (And of those a bounded number: a list of 190,000 songs of another computer was read in ten
// seconds, with three million looks for files; over a network that was most of an hour.)
TEST(TextIn, TheFewNamesThatTellAreFoundInALongList) {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("arietta-text-in-" + std::to_string(std::random_device{}())) / "Čitav album";
	fs::create_directories(dir);
	std::string list = "#EXTM3U\n";
	for (int i = 0; i < 6000; ++i) list += i == 4321 ? "Ku\xE6" "a.flac\n" : "Song " + std::to_string(i) + ".flac\n";
	std::ofstream(dir / "Kuća.flac") << "x";
	const PlaylistFile read = parse_m3u(list, dir.generic_string());
	ASSERT_EQ(read.entries.size(), 6000u);
	EXPECT_EQ(read.entries[4321].ref.path, (dir / "Kuća.flac").generic_string());
	fs::remove_all(dir.parent_path());
}

// The folder that every song of a list lies in may be the one name in it with letters of the old code page: the songs that
// are there tell it, though the only one with such letters of its own is gone.
TEST(TextIn, TheFolderOfAllTheSongsTellsTheCodePageToo) {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("arietta-text-in-" + std::to_string(std::random_device{}()));
	fs::create_directories(dir / "Kuća");
	std::string list;
	for (int i = 1; i <= 5; ++i) {
		std::ofstream(dir / "Kuća" / (std::to_string(i) + ".flac")) << "x";
		list += "Ku\xE6" "a/" + std::to_string(i) + ".flac\n";
	}
	for (const std::string more : {"", "Ku\xE6" "a/Mi\xE6" "o.flac\n", "Ku\xE6" "a/Gone.flac\n"}) {
		const PlaylistFile read = parse_m3u(list + more, dir.generic_string());
		ASSERT_EQ(read.entries.size(), more.empty() ? 5u : 6u);
		EXPECT_EQ(read.entries[0].ref.path, (dir / "Kuća" / "1.flac").generic_string()) << more;
	}
	fs::remove_all(dir);
}

TEST(TextIn, WhateverTheBytesWhatComesOutIsUtf8) {
	std::mt19937 rng(11);
	for (int round = 0; round < 3000; ++round) {
		std::string bytes((size_t)(rng() % 200), '\0');
		// Mostly bytes above ASCII, in rows and alone, with line breaks and plain letters between.
		for (char& c : bytes) {
			const unsigned kind = rng() % 10;
			c = kind < 5 ? (char)(0x80 + rng() % 0x80) : kind < 9 ? (char)(0x20 + rng() % 0x5F) : kind == 9 && rng() % 2 ? '\n' : (char)(rng() % 256);
		}
		const std::string out = text_to_utf8(bytes);
		ASSERT_TRUE(valid_utf8(out)) << "round " << round;
	}
}
