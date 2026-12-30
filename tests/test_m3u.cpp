// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Playlist files: what is read from the kinds found in the wild, and what is written.
#include <gtest/gtest.h>

#include <chrono>
#include <clocale>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "engine/m3u.h"
#include "engine/numbers.h"
#include "engine/path_text.h"
#include "engine/source.h"
#include "engine/text_in.h"
#include "sacd_test_image.h"
#include "test_files.h"
#include "portable.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

fs::path folder(const std::string& name) {
	const fs::path dir = test_files::temp_dir() / name;
	fs::remove_all(dir);
	fs::create_directories(dir);
	return dir;
}

void put(const fs::path& path, const std::string& text) {
	fs::create_directories(path.parent_path());
	std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
	std::fwrite(text.data(), 1, text.size(), f);
	std::fclose(f);
}

std::vector<std::string> paths(const PlaylistFile& list) {
	std::vector<std::string> out;
	for (const PlaylistFileEntry& e : list.entries) out.push_back(e.ref.path);
	return out;
}

}  // namespace

TEST(M3u, KnowsItsFilesByTheirNames) {
	EXPECT_TRUE(is_playlist_file("list.m3u"));
	EXPECT_TRUE(is_playlist_file("/music/Late Evening.M3U8"));
	EXPECT_FALSE(is_playlist_file("list.m3u.flac"));
	EXPECT_FALSE(is_playlist_file("m3u"));
	EXPECT_TRUE(is_playlist_file("list.pls"));
	EXPECT_TRUE(is_playlist_file("Some List.XSPF"));
	EXPECT_FALSE(is_playlist_file("list.xml"));
	EXPECT_EQ(playlist_kind("a.PLS"), PlaylistKind::Pls);
	EXPECT_EQ(playlist_kind("a.xspf"), PlaylistKind::Xspf);
	EXPECT_EQ(playlist_kind("a.m3u8"), PlaylistKind::M3u);
}

// A name in a list or a sheet that points at another computer's share is never looked up (on
// Windows that signs in to it with the listener's name), unless the list lies on that computer.
TEST(M3u, ANameOfAnotherComputer) {
	EXPECT_EQ(share_host("//NAS/Music/a.flac"), "nas");
	EXPECT_EQ(share_host("//?/UNC/Server/share/a.flac"), "server");
	EXPECT_EQ(share_host("//./pipe/x"), "");
	EXPECT_EQ(share_host("//?/C:/Music/a.flac"), "");
	EXPECT_EQ(share_host("/home/someone/a.flac"), "");
	EXPECT_EQ(share_host("C:/Music/a.flac"), "");
	EXPECT_EQ(share_host("///a"), "");
	EXPECT_TRUE(names_another_computer("//203.0.113.5/a/b.mp3", "C:/Music/list.m3u"));
	EXPECT_TRUE(names_another_computer("//203.0.113.5/a/b.mp3", "//nas/music/list.m3u"));
	EXPECT_FALSE(names_another_computer("//nas/music/a/b.mp3", "//NAS/music/list.m3u"));
	EXPECT_FALSE(names_another_computer("C:/Music/a.flac", "//nas/music/list.m3u"));
	EXPECT_FALSE(names_another_computer("/music/a.flac", "/music/list.m3u"));
}

TEST(M3u, ThePlainList) {
	const PlaylistFile list = parse_m3u("one.flac\n\n  sub/two.mp3  \r\n/else/where/three.dsf\n../up/four.wav\n./five.ogg", "/music/lists");
	EXPECT_EQ(paths(list), (std::vector<std::string>{"/music/lists/one.flac", "/music/lists/sub/two.mp3", "/else/where/three.dsf", "/music/up/four.wav", "/music/lists/five.ogg"}));
	EXPECT_EQ(list.name, "");
	EXPECT_EQ(list.passed_over, 0);
	for (const PlaylistFileEntry& e : list.entries) {
		EXPECT_EQ(e.ref.subtrack, -1);
		EXPECT_EQ(e.seconds, 0);
		EXPECT_EQ(e.title, "");
	}
}

TEST(M3u, TheExtendedList) {
	const PlaylistFile list = parse_m3u("\xEF\xBB\xBF#EXTM3U\r\n"
	                                    "#PLAYLIST: Late evening \r\n"
	                                    "#EXTINF:215,Nina Example - A Song, with a comma\r\n"
	                                    "a.flac\r\n"
	                                    "#EXTINF:-1 tvg-id=\"x\",No Length\r\n"
	                                    "#EXTGRP:something another player wrote\r\n"
	                                    "b.flac\r\n"
	                                    "#extinf:12.6,lower case\r\n"
	                                    "c.flac\r\n"
	                                    "d.flac\r\n",
	                                    "/m");
	ASSERT_EQ(list.entries.size(), 4u);
	EXPECT_EQ(list.name, "Late evening");
	EXPECT_EQ(list.entries[0].title, "Nina Example - A Song, with a comma");
	EXPECT_EQ(list.entries[0].seconds, 215);
	EXPECT_EQ(list.entries[1].title, "No Length");
	EXPECT_EQ(list.entries[1].seconds, 0);
	EXPECT_EQ(list.entries[2].title, "lower case");
	EXPECT_DOUBLE_EQ(list.entries[2].seconds, 12.6);
	// What is said about one file is not said about the next.
	EXPECT_EQ(list.entries[3].title, "");
	EXPECT_EQ(list.entries[3].seconds, 0);
}

TEST(M3u, AddressesNamesFromWindowsAndOldText) {
	const PlaylistFile list = parse_m3u("file:///music/With%20Space/a%23b.flac\n"
	                                    "file://localhost/music/b.flac\n"
	                                    "http://radio.example/stream\n"
	                                    "HTTPS://radio.example/other\n"
	                                    "rtsp://radio.example/third\n"
	                                    "Album\\Disc 1\\01 Song.flac\n"
	                                    "mixed/both\\kinds.flac\n",
	                                    "/lists");
#ifdef _WIN32
	// A backslash is always a separator there.
	const char* const mixed = "/lists/mixed/both/kinds.flac";
#else
	const char* const mixed = "/lists/mixed/both\\kinds.flac";
#endif
	// Stations stay as their addresses, in their places; other addresses are passed over.
	EXPECT_EQ(paths(list), (std::vector<std::string>{"/music/With Space/a#b.flac", "/music/b.flac", "http://radio.example/stream", "HTTPS://radio.example/other",
	                                                 "/lists/Album/Disc 1/01 Song.flac", mixed}));
	EXPECT_EQ(list.passed_over, 1);
	// And are written as they are.
	PlaylistFile with_station;
	with_station.entries.push_back({TrackRef{"https://radio.example/live?x=1"}, "Some Radio", 0});
	EXPECT_EQ(format_m3u(with_station, "/lists"), "#EXTM3U\n#EXTINF:0,Some Radio\nhttps://radio.example/live?x=1\n");
	EXPECT_EQ(paths(parse_m3u(format_m3u(with_station, "/lists"), "/lists")), (std::vector<std::string>{"https://radio.example/live?x=1"}));
	// Text from before UTF-8: the Western code page, with its own signs between 0x80 and 0x9F.
	const PlaylistFile old = parse_m3u("#EXTINF:100,Bj\xF6rk \x96 J\xF3ga\nBj\xF6rk/J\xF3ga.mp3\n", "/m");
	ASSERT_EQ(old.entries.size(), 1u);
	EXPECT_EQ(old.entries[0].title, "Björk – Jóga");
	EXPECT_EQ(old.entries[0].ref.path, "/m/Björk/Jóga.mp3");
	// And the same in UTF-8 stays as it is.
	const PlaylistFile modern = parse_m3u("Björk/Jóga.mp3\n日本/曲.flac\n", "/m");
	EXPECT_EQ(paths(modern), (std::vector<std::string>{"/m/Björk/Jóga.mp3", "/m/日本/曲.flac"}));
}

// Programs that do not know a length write "NaN" or "inf" as well as -1, and what is not a number
// must not go on as one: the library's file has no place for it, and every scan that met such a
// list ended there.
TEST(M3u, WhatIsNoLengthIsNone) {
	for (const char* said : {"-1", "", "NaN", "nan", "-nan", "inf", "Infinity", "-inf", "1e300", "1e400", "10000000"}) {
		SCOPED_TRACE(said);
		const std::string length = said;
		const PlaylistFile m3u = parse_m3u("#EXTINF:" + length + ",Gone\ngone.mp3\n", "/m");
		ASSERT_EQ(m3u.entries.size(), 1u);
		EXPECT_EQ(m3u.entries[0].seconds, 0.0);
		EXPECT_EQ(m3u.entries[0].title, "Gone");
		const PlaylistFile pls = parse_pls("[playlist]\nFile1=gone.mp3\nLength1=" + length + "\n", "/m");
		ASSERT_EQ(pls.entries.size(), 1u);
		EXPECT_EQ(pls.entries[0].seconds, 0.0);
		// (Thousandths of a second there.)
		const PlaylistFile xspf = parse_xspf("<playlist><trackList><track><location>gone.mp3</location><duration>" + length + (length == "10000000" ? "000" : "") + "</duration></track></trackList></playlist>", "/m");
		ASSERT_EQ(xspf.entries.size(), 1u);
		EXPECT_EQ(xspf.entries[0].seconds, 0.0);
	}
	EXPECT_EQ(parse_m3u("#EXTINF:215,There\na.mp3\n", "/m").entries.at(0).seconds, 215.0);
	EXPECT_EQ(parse_pls("[playlist]\nFile1=a.mp3\nLength1=215\n", "/m").entries.at(0).seconds, 215.0);
	// The words the C library takes for numbers are none anywhere text is read as one.
	for (const char* said : {"nan", "NaN", "inf", "+inf", "-Infinity", "nan(1)"}) {
		size_t used = 7;
		EXPECT_EQ(parse_number(said, -3, &used), -3.0) << said;
		EXPECT_EQ(used, 0u) << said;
	}
}

// "%F6" stands for a byte, and the byte may be a letter of an old code page. What it makes must be
// text all the same: a name that is not UTF-8 is no path on Windows, where it ended the scan.
TEST(M3u, PercentSignsOfAnOldCodePage) {
	for (const PlaylistFile& list : {parse_m3u("file:///C:/Music/Bj%F6rk.mp3\n", "C:/Music/Lists"), parse_pls("[playlist]\nFile1=file:///C:/Music/Bj%F6rk.mp3\n", "C:/Music/Lists"),
	                                 parse_xspf("<playlist><trackList><track><location>file:///C:/Music/Bj%F6rk.mp3</location></track></trackList></playlist>", "C:/Music/Lists")})
		EXPECT_EQ(paths(list), (std::vector<std::string>{"C:/Music/Bj\xC3\xB6rk.mp3"}));
	const PlaylistFile relative = parse_xspf("<playlist><trackList><track><location>Bj%F6rk.mp3</location></track><track><location>a&#xD800;b.mp3</location></track>"
	                                         "<track><location>c%00d.mp3</location></track></trackList></playlist>", test_system::from_top("/m"));
	ASSERT_EQ(relative.entries.size(), 3u);
	EXPECT_EQ(relative.entries[0].ref.path, test_system::from_top("/m/Bj\xC3\xB6rk.mp3"));
	EXPECT_TRUE(valid_utf8(relative.entries[1].ref.path)) << testing::PrintToString(relative.entries[1].ref.path);
	EXPECT_EQ(relative.entries[2].ref.path.find('\0'), std::string::npos) << "no name holds such a byte";
	// However many of them a list has: anybody may have put it into a music folder, and each is tried
	// in some thirty code pages.
	std::string many;
	for (int i = 0; i < 100000; ++i) many += "file:///nowhere/%F6" + std::to_string(i) + ".mp3\n";
	const auto begun = std::chrono::steady_clock::now();
	EXPECT_EQ(parse_m3u(many, "/nowhere").entries.size(), 100000u);
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count(), 20.0) << "it was minutes";
	// The file that is there says which code page it was.
	const fs::path dir = folder("m3u-percent-page");
	put(dir / fs::path(u8"\u010Caj.mp3"), "x");               // "Čaj", 0xC8 in the Central European page, "È" in the Western one
	const PlaylistFile named = parse_m3u("%C8aj.mp3\nfile://" + std::string(dir.generic_string()[0] == '/' ? "" : "/") + dir.generic_string() + "/%C8aj.mp3\n", dir.generic_string());
	EXPECT_EQ(paths(named), (std::vector<std::string>(2, dir.generic_string() + "/\xC4\x8C" "aj.mp3")));
#ifndef _WIN32
	// Names are bytes here: a file really called so is found by them.
	put(dir / "Bj\xF6rk.mp3", "x");
	EXPECT_EQ(paths(parse_m3u("file://" + dir.generic_string() + "/Bj%F6rk.mp3\n", dir.generic_string())), (std::vector<std::string>{dir.generic_string() + "/Bj\xF6rk.mp3"}));
#endif
}

// VLC writes the names of files near the list as the end of their addresses: percent-encoded,
// without the "file:" in front. A file that is there by the name as written goes first.
TEST(M3u, PercentSignsInANameWithoutAScheme) {
	const fs::path dir = folder("m3u-percent-names");
	const std::string at = dir.generic_string();
	for (const char* name : {"01 One Song.flac", "100%25.flac", "50%20off.flac", "50 off.flac", "Sub/02 Two.flac", "20%.flac"}) put(dir / name, "x");
	put(dir / fs::path(u8"Caf\u00E9.flac"), "x");
	const std::vector<std::string> meant = {at + "/01 One Song.flac",       at + "/100%25.flac",  at + "/50%20off.flac", at + "/Caf\xC3\xA9.flac",
	                                        at + "/nowhere%20at%20all.flac", at + "/Sub/02 Two.flac", at + "/20%.flac"};
	EXPECT_EQ(paths(parse_m3u("01%20One%20Song.flac\n100%25.flac\n50%20off.flac\nCaf%C3%A9.flac\nnowhere%20at%20all.flac\nSub/02%20Two.flac\n20%.flac\n", at)), meant);
	EXPECT_EQ(paths(parse_pls("[playlist]\nFile1=01%20One%20Song.flac\nFile2=100%25.flac\nFile3=50%20off.flac\nFile4=Caf%C3%A9.flac\nFile5=nowhere%20at%20all.flac\n"
	                          "File6=Sub/02%20Two.flac\nFile7=20%.flac\n", at)), meant);
	// An XSPF location is an address: decoded once, always.
	put(dir / "a b.flac", "x");
	EXPECT_EQ(paths(parse_xspf("<playlist><trackList><track><location>a%2520b.flac</location></track><track><location>a%20b.flac</location></track></trackList></playlist>", at)),
	          (std::vector<std::string>{at + "/a%20b.flac", at + "/a b.flac"}));
}

// What such a name may mean where its file is not there to say it: its last part decoded, then one more each time.
TEST(M3u, WhatAPercentEncodedNameMayMean) {
	const auto readings = [](const char* path) { return percent_readings(path); };
	EXPECT_EQ(readings("/m/01%20One.flac"), (std::vector<std::string>{"/m/01 One.flac"}));
	EXPECT_EQ(readings("/m/5%20 Lists/My%20Mix/Plain/02%20Two.flac"),
	          (std::vector<std::string>{"/m/5%20 Lists/My%20Mix/Plain/02 Two.flac", "/m/5%20 Lists/My Mix/Plain/02 Two.flac", "/m/5  Lists/My Mix/Plain/02 Two.flac"}));
	EXPECT_EQ(readings("My%20Mix/02.flac"), (std::vector<std::string>{"My Mix/02.flac"}));
	EXPECT_EQ(readings("/m/Caf%C3%A9.flac"), (std::vector<std::string>{"/m/Caf\xC3\xA9.flac"}));
	EXPECT_EQ(readings("/m/Bj%F6rk.flac"), (std::vector<std::string>{"/m/Bj\xC3\xB6rk.flac"}));   // an old code page
	std::string deep;
	for (int i = 0; i < 100000; ++i) deep += "/a%20b";
	EXPECT_TRUE(readings(deep.c_str()).empty());
	EXPECT_EQ(readings(deep.substr(0, 600).c_str()).size(), 32u);
	for (const char* nothing : {"", "/", "/m/plain.flac", "/m/100%.flac", "/m/%00.flac", "/m/%zz.flac", "%"}) EXPECT_TRUE(readings(nothing).empty()) << nothing;
}

TEST(M3u, PartsOfFilesInAriettasOwnLine) {
	const PlaylistFile list = parse_m3u("#ARIETTA:track=3,area=multichannel\n"
	                                    "#EXTINF:301,Second Movement\n"
	                                    "disc.iso\n"
	                                    "#ARIETTA: from=12.5 , to=40.25, track=2\n"
	                                    "album.flac\n"
	                                    "#ARIETTA:track=0,from=-4,nonsense,area=\n"
	                                    "plain.flac\n"
	                                    "after.flac\n",
	                                    "/m");
	ASSERT_EQ(list.entries.size(), 4u);
	EXPECT_EQ(list.entries[0].ref.subtrack, 2);
	EXPECT_EQ(list.entries[0].ref.area, TrackRef::Area::Multichannel);
	EXPECT_EQ(list.entries[0].title, "Second Movement");
	EXPECT_EQ(list.entries[1].ref.subtrack, 1);
	EXPECT_DOUBLE_EQ(list.entries[1].ref.from, 12.5);
	EXPECT_DOUBLE_EQ(list.entries[1].ref.to, 40.25);
	EXPECT_EQ(list.entries[1].ref.area, TrackRef::Area::Stereo);
	// What makes no sense is passed over, and nothing carries over to the next file.
	for (const size_t i : {2u, 3u}) {
		EXPECT_EQ(list.entries[i].ref.subtrack, -1);
		EXPECT_EQ(list.entries[i].ref.from, 0);
		EXPECT_EQ(list.entries[i].ref.area, TrackRef::Area::Stereo);
	}
}

TEST(M3u, WritesNamesRelativeWhereTheMusicIsNear) {
	PlaylistFile list;
	list.name = "Late\nevening";
	const auto add = [&](const std::string& path, const std::string& title, double seconds) {
		PlaylistFileEntry e;
		e.ref.path = path;
		e.title = title;
		e.seconds = seconds;
		list.entries.push_back(e);
		return &list.entries.back();
	};
	using test_system::from_top;
	add(from_top("/music/lists/inside/a.flac"), "Artist - A", 215.4);
	add(from_top("/music/Album/b.flac"), "B", 0);
	add(from_top("/other/Album/c.flac"), "", 61.5);              // would have to climb to the top of the disk: written whole
	add(from_top("/music/lists/deep/er/../../up.flac"), "", 0);
	add(from_top("/music/lists/#1 hit.flac"), "", 0);
	auto* image = add(from_top("/music/discs/disc.iso"), "From a disc", 300);
	image->ref.subtrack = 2;
	image->ref.area = TrackRef::Area::Multichannel;
	auto* part = add(from_top("/music/lists/album.flac"), "A part", 28);
	part->ref.subtrack = 1;
	part->ref.from = 12.5;
	part->ref.to = 40.25;
	const std::string text = format_m3u(list, from_top("/music/lists"));
	EXPECT_EQ(text, "#EXTM3U\n"
	                "#PLAYLIST:Late evening\n"
	                "#EXTINF:215,Artist - A\n"
	                "inside/a.flac\n"
	                "#EXTINF:0,B\n"
	                "../Album/b.flac\n"
	                "#EXTINF:62,\n" +
	                from_top("/other/Album/c.flac\n") +
	                "up.flac\n"
	                "./#1 hit.flac\n"
	                "#ARIETTA:track=3,area=multichannel\n"
	                "#EXTINF:300,From a disc\n"
	                "../discs/disc.iso\n"
	                "#ARIETTA:track=2,from=12.5,to=40.25\n"
	                "#EXTINF:28,A part\n"
	                "album.flac\n");
	// Read back, it is the same list.
	const PlaylistFile back = parse_m3u(text, from_top("/music/lists"));
	ASSERT_EQ(back.entries.size(), list.entries.size());
	EXPECT_EQ(back.name, "Late evening");
	for (size_t i = 0; i < back.entries.size(); ++i) {
		EXPECT_EQ(back.entries[i].ref.path, fs::path(list.entries[i].ref.path).lexically_normal().generic_string()) << i;
		EXPECT_EQ(back.entries[i].title, list.entries[i].title) << i;
		EXPECT_EQ(back.entries[i].ref.from, list.entries[i].ref.from) << i;
		EXPECT_EQ(back.entries[i].ref.to, list.entries[i].ref.to) << i;
		EXPECT_EQ(back.entries[i].ref.area, list.entries[i].ref.area) << i;
		EXPECT_EQ(back.entries[i].ref.subtrack, list.entries[i].ref.subtrack) << i;
	}
}

// A program that uses Qt has the C library write numbers the way the computer's owner does, with
// a comma in half the world. Playlists are written and read with a point all the same.
TEST(M3u, NumbersHaveAPointWhateverTheComputersWayWithNumbers) {
	const std::string before = std::setlocale(LC_NUMERIC, nullptr);
	const char* found = nullptr;
	for (const char* name : {"de_DE.UTF-8", "hr_HR.UTF-8", "fr_FR.UTF-8", "de_DE.utf8", "hr_HR.utf8", "fr_FR.utf8"})
		if (!found && std::setlocale(LC_NUMERIC, name)) found = name;
	if (!found) GTEST_SKIP() << "no way of writing numbers with a comma is installed here";
	char how[16];
	std::snprintf(how, sizeof how, "%.1f", 1.5);
	ASSERT_STREQ(how, "1,5") << found;
	PlaylistFile list;
	PlaylistFileEntry e;
	e.ref.path = test_system::from_top("/m/album.flac");
	e.ref.subtrack = 1;
	e.ref.from = 12.5;
	e.ref.to = 40.25;
	e.seconds = 27.75;
	e.title = "A part";
	list.entries.push_back(e);
	const std::string text = format_m3u(list, test_system::from_top("/m"));
	const PlaylistFile back = parse_m3u("#EXTINF:12.6,Title\nfirst.flac\n" + text, test_system::from_top("/m"));
	std::setlocale(LC_NUMERIC, before.c_str());
	EXPECT_EQ(text, "#EXTM3U\n#ARIETTA:track=2,from=12.5,to=40.25\n#EXTINF:28,A part\nalbum.flac\n");
	ASSERT_EQ(back.entries.size(), 2u);
	EXPECT_DOUBLE_EQ(back.entries[0].seconds, 12.6);
	EXPECT_DOUBLE_EQ(back.entries[1].ref.from, 12.5);
	EXPECT_DOUBLE_EQ(back.entries[1].ref.to, 40.25);
}

TEST(M3u, FilesAreReadAndWritten) {
	const fs::path dir = folder("m3u-files");
	PlaylistFile list;
	list.name = "On disk";
	PlaylistFileEntry e;
	e.ref.path = (dir / "music" / "a.flac").generic_string();
	e.title = "A";
	list.entries.push_back(e);
	const std::string file = (dir / "lists" / "on disk.m3u8").generic_string();
	std::string error;
	EXPECT_FALSE(write_m3u(file, list, &error));                  // no such folder
	EXPECT_FALSE(error.empty());
	fs::create_directories(dir / "lists");
	ASSERT_TRUE(write_m3u(file, list, &error));
	EXPECT_FALSE(fs::exists(file + ".part"));
	PlaylistFile back;
	ASSERT_TRUE(read_playlist(file, back, &error));
	EXPECT_EQ(back.name, "On disk");
	EXPECT_EQ(paths(back), std::vector<std::string>{e.ref.path});
	EXPECT_FALSE(read_playlist((dir / "nothing.m3u").generic_string(), back, &error));
	EXPECT_TRUE(back.entries.empty());
}

// A playlist named to the player is its files in its order; a disc image in it is all of its
// tracks, unless the list says which.
TEST(M3u, APlaylistIsPlayedAsItsTracks) {
	const fs::path dir = folder("m3u-play");
	const Bytes wav = test_files::wav(1, 8000, 16, Bytes(8000 * 2, 0));
	put(dir / "music" / "one.wav", std::string(wav.begin(), wav.end()));
	put(dir / "music" / "two.wav", std::string(wav.begin(), wav.end()));
	sacd_test::ImageSpec spec;
	spec.tracks = {{2, 4, "Alpha"}, {6, 4, "Beta"}, {10, 4, "Gamma"}};
	for (unsigned i = 0; i < 14; ++i) spec.frames.push_back(Bytes((size_t)4704 * 2, (uint8_t)(0x69 + i)));
	const sacd_test::Image image = sacd_test::write_image("m3u-disc.iso", spec);
	put(dir / "lists" / "inner.m3u", "../music/one.wav\n");
	put(dir / "lists" / "mine.m3u", "../music/two.wav\n"
	                                 "../music/one.wav\n"
	                                 "inner.m3u\n"
	                                 "../music/gone.wav\n" +
	                                         image.path + "\n"
	                                                      "#ARIETTA:track=2\n" +
	                                         image.path + "\n");
	const std::vector<TrackRef> tracks = expand_path((dir / "lists" / "mine.m3u").generic_string());
	ASSERT_EQ(tracks.size(), 7u);
	EXPECT_EQ(tracks[0].path, (dir / "music" / "two.wav").generic_string());
	EXPECT_EQ(tracks[1].path, (dir / "music" / "one.wav").generic_string());
	EXPECT_EQ(tracks[2].path, (dir / "music" / "gone.wav").generic_string());         // named, though it is not there: the player says so when its turn comes
	for (int i = 0; i < 3; ++i) {
		EXPECT_EQ(tracks[3 + (size_t)i].path, image.path);
		EXPECT_EQ(tracks[3 + (size_t)i].subtrack, i);
	}
	EXPECT_EQ(tracks[6].path, image.path);
	EXPECT_EQ(tracks[6].subtrack, 1);
	EXPECT_NE(open_source(tracks[0]), nullptr);
	EXPECT_NE(open_source(tracks[6]), nullptr);
	EXPECT_TRUE(expand_path((dir / "lists" / "none.m3u").generic_string()).empty());
}

// PLS: Winamp's kind, also what stations hand out. Files and stations alike, in the order of
// their numbers whatever the order of the lines.
TEST(Pls, FilesAndStations) {
	const PlaylistFile list = parse_pls("[playlist]\r\nNumberOfEntries=6\r\n"
	                                    "File2=http://two.example/live\r\nTitle2=Second\r\n"
	                                    "File1=https://one.example/stream\r\nTitle1=First Radio\r\nLength1=-1\r\n"
	                                    "file3=../Music/Bj\xF6rk/J\xF3ga.mp3\r\ntitle3=Bj\xF6rk - J\xF3ga\r\nLENGTH3=305\r\n"
	                                    "File4=sub\\dir\\c.ogg\r\n"
	                                    "File5=file:///music/With%20Space/b.flac\r\nArietta5=track=2,area=multichannel\r\n"
	                                    "File6=rtsp://radio.example/third\r\nTitle7=a title for nothing\r\nVersion=2\r\n",
	                                    "/lists");
	EXPECT_EQ(paths(list), (std::vector<std::string>{"https://one.example/stream", "http://two.example/live", "/Music/Björk/Jóga.mp3", "/lists/sub/dir/c.ogg", "/music/With Space/b.flac"}));
	EXPECT_EQ(list.passed_over, 1);
	ASSERT_EQ(list.entries.size(), 5u);
	EXPECT_EQ(list.entries[0].title, "First Radio");
	EXPECT_EQ(list.entries[0].seconds, 0);                     // -1: a station has no length
	EXPECT_EQ(list.entries[2].title, "Björk - Jóga");          // from the Western code page of its time
	EXPECT_EQ(list.entries[2].seconds, 305);
	EXPECT_EQ(list.entries[4].ref.subtrack, 1);
	EXPECT_EQ(list.entries[4].ref.area, TrackRef::Area::Multichannel);
	EXPECT_EQ(list.entries[3].ref.subtrack, -1);
	EXPECT_TRUE(parse_pls("[playlist]\nNumberOfEntries=0\n", "/lists").entries.empty());
	EXPECT_TRUE(parse_pls("#EXTM3U\na.flac\n", "/lists").entries.empty());

	// Written: names near the list relative to it, stations as they are, the part of a file in
	// Arietta's own key, which other players pass over.
	const std::string top = test_system::from_top("/music");
	PlaylistFile out;
	out.entries.push_back({TrackRef{top + "/Ann/One.flac"}, "One", 100.4, "Ann", "First"});
	out.entries.push_back({TrackRef{"https://radio.example/live?x=1&y=2"}, "Some Radio", 0});
	TrackRef part{top + "/Disc.iso", 2, TrackRef::Area::Multichannel};
	out.entries.push_back({part, "Third", 301});
	const std::string text = format_pls(out, top + "/Lists");
	EXPECT_EQ(text, "[playlist]\n"
	                "File1=../Ann/One.flac\nTitle1=Ann - One\nLength1=100\n"
	                "File2=https://radio.example/live?x=1&y=2\nTitle2=Some Radio\nLength2=-1\n"
	                "File3=../Disc.iso\nTitle3=Third\nLength3=301\nArietta3=track=3,area=multichannel\n"
	                "NumberOfEntries=3\nVersion=2\n");
	const PlaylistFile back = parse_pls(text, top + "/Lists");
	EXPECT_EQ(paths(back), (std::vector<std::string>{top + "/Ann/One.flac", "https://radio.example/live?x=1&y=2", top + "/Disc.iso"}));
	EXPECT_EQ(back.entries[2].ref.subtrack, 2);
	EXPECT_EQ(back.entries[2].ref.area, TrackRef::Area::Multichannel);
}

// XSPF: the XML kind (VLC, Audacious, Strawberry). Locations are addresses, relative to the
// playlist or whole, percent-encoded; titles, artists and albums apart.
// Line ends of an old Mac, a comma inside what stands before a title, an address on a line of its own.
TEST(M3u, FormsOtherProgramsWrite) {
	const PlaylistFile mac = parse_m3u("#EXTM3U\r#EXTINF:10,One\r/music/a.mp3\r#EXTINF:11,Two\r/music/b.mp3\r", "/music");
	ASSERT_EQ(mac.entries.size(), 2u);
	EXPECT_EQ(mac.entries[0].title, "One");
	EXPECT_EQ(mac.entries[1].title, "Two");
	const PlaylistFile pls = parse_pls("[playlist]\rFile1=/music/a.mp3\rTitle1=One\r", "/music");
	ASSERT_EQ(pls.entries.size(), 1u);
	EXPECT_EQ(pls.entries[0].title, "One");
	const PlaylistFile quoted = parse_m3u("#EXTINF:-1 group-title=\"Pop, Rock\",Radio One\nhttp://radio.example/1\n#EXTINF:215,Artist - \"Title\", live\n/music/a.mp3\n"
	                                      "#EXTINF:-1 tvg-name=\"Never closed,Radio Two\nhttp://radio.example/2\n", "/music");
	ASSERT_EQ(quoted.entries.size(), 3u);
	EXPECT_EQ(quoted.entries[0].title, "Radio One");
	EXPECT_EQ(quoted.entries[1].title, "Artist - \"Title\", live");
	EXPECT_EQ(quoted.entries[2].title, "Radio Two");
	const PlaylistFile xspf = parse_xspf("<playlist version=\"1\"><trackList><track><location>\n    file:///music/a.flac\n  </location></track></trackList></playlist>", "/music");
	ASSERT_EQ(xspf.entries.size(), 1u);
	EXPECT_NE(xspf.entries[0].ref.path.find("music/a.flac"), std::string::npos) << xspf.entries[0].ref.path;
}

// No list of music has hundreds of thousands of entries; one made of nothing but short lines took all
// the memory there is.
TEST(M3u, AListWithoutEndIsReadSoFar) {
	std::string many;
	for (int i = 0; i < 300000; ++i) many += "a\n";
	const PlaylistFile list = parse_m3u(many, "/music");
	EXPECT_TRUE(list.too_long);
	EXPECT_EQ(list.entries.size(), 200000u);
	EXPECT_FALSE(parse_m3u("a.mp3\nb.mp3\n", "/music").too_long);
}

// A list that is not read to its end is not taken for the whole: neither one of more bytes than any list has, cut
// off in the middle of a name, nor one of more entries. Whoever asked for it is told.
TEST(M3u, AListTooLongToBeReadWholeIsRefused) {
	const std::filesystem::path dir = test_files::temp_dir() / "m3u-too-long";
	std::filesystem::create_directories(dir);
	for (const char* name : {"list.m3u", "list.pls", "list.xspf"}) {
		SCOPED_TRACE(name);
		const std::string kind = name, path = (dir / name).generic_string();
		std::string text = kind == "list.pls" ? "[playlist]\nFile1=/music/a.mp3\n;" : kind == "list.xspf" ? "<playlist><trackList><track><location>/music/a.mp3</location></track><!--" : "/music/a.mp3\n#";
		const std::string end = kind == "list.pls" ? "\nFile2=/music/b.mp3\n" : kind == "list.xspf" ? "--><track><location>/music/b.mp3</location></track></trackList></playlist>" : "\n/music/b.mp3\n";
		const auto write = [&](size_t bytes) {
			std::string all = text;
			all.resize(bytes - end.size(), 'x');
			all += end;
			std::FILE* f = std::fopen(path.c_str(), "wb");
			std::fwrite(all.data(), 1, all.size(), f);
			std::fclose(f);
		};
		PlaylistFile list;
		std::string error;
		write((64u << 20) + 12);
		EXPECT_FALSE(read_playlist(path, list, &error));
		EXPECT_TRUE(list.too_long);
		EXPECT_NE(error.find("longer than"), std::string::npos) << error;
		error.clear();
		write(64u << 20);
		EXPECT_TRUE(read_playlist(path, list, &error)) << error;
		EXPECT_FALSE(list.too_long);
		EXPECT_EQ(list.entries.size(), 2u);
		std::filesystem::remove(path);
	}
	std::string many;
	for (int i = 0; i < 200000; ++i) many += "a\n";
	const std::string path = (dir / "many.m3u").generic_string();
	// (What stands behind the last of as many as may be counts only where it is another.)
	for (const auto& [end, whole] : {std::pair{"", true}, {"# end\n", true}, {"\n#EXTINF:1,b\n", true}, {"a\n", false}}) {
		std::FILE* f = std::fopen(path.c_str(), "wb");
		std::fwrite(many.data(), 1, many.size(), f);
		std::fputs(end, f);
		std::fclose(f);
		PlaylistFile list;
		EXPECT_EQ(read_playlist(path, list), whole) << end;
		EXPECT_EQ(list.too_long, !whole);
		EXPECT_EQ(list.entries.size(), 200000u);
	}
	std::filesystem::remove(path);
}

TEST(Xspf, WhatOtherPlayersWrite) {
	const PlaylistFile list = parse_xspf(
	    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	    "<playlist xmlns=\"http://xspf.org/ns/0/\" xmlns:vlc=\"http://www.videolan.org/vlc/playlist/ns/0/\" version=\"1\">\n"
	    "\t<title>Late &amp; Early</title>\n"
	    "\t<trackList>\n"
	    "\t\t<track>\n\t\t\t<location>file:///music/With%20Space/a%23b.flac</location>\n\t\t\t<title>A &lt;Song&gt;</title>\n"
	    "\t\t\t<creator>Nina Example</creator>\n\t\t\t<album>Album</album>\n\t\t\t<duration>215500</duration>\n"
	    "\t\t\t<extension application=\"http://www.videolan.org/vlc/playlist/0\"><vlc:id>0</vlc:id></extension>\n\t\t</track>\n"
	    "\t\t<track><location>../Music/Bj%C3%B6rk/J%C3%B3ga.mp3</location></track>\n"
	    "\t\t<track><location>Album/02 Two.flac</location></track>\n"
	    "\t\t<track><location>http://radio.example/live?a=1&amp;b=2</location><title>Radio</title></track>\n"
	    "\t\t<track><location>smb://server/share/x.flac</location></track>\n"
	    "\t\t<track><title>no location</title></track>\n"
	    "\t\t<track><location>disc.iso</location><meta rel=\"https://github.com/ariettaplayer/arietta/part\">track=3,area=multichannel</meta>"
	    "<meta rel='other'>track=9</meta></track>\n"
	    "\t\t<track><location>file:/music/c.flac</location></track>\n"
	    "\t</trackList>\n"
	    "\t<extension application=\"http://www.videolan.org/vlc/playlist/0\"><vlc:item tid=\"0\"/></extension>\n"
	    "</playlist>\n",
	    "/lists");
	EXPECT_EQ(list.name, "Late & Early");
	EXPECT_EQ(paths(list), (std::vector<std::string>{"/music/With Space/a#b.flac", "/Music/Björk/Jóga.mp3", "/lists/Album/02 Two.flac", "http://radio.example/live?a=1&b=2",
	                                                 "/lists/disc.iso", "/music/c.flac"}));
	EXPECT_EQ(list.passed_over, 2);
	ASSERT_EQ(list.entries.size(), 6u);
	EXPECT_EQ(list.entries[0].title, "A <Song>");
	EXPECT_EQ(list.entries[0].artist, "Nina Example");
	EXPECT_EQ(list.entries[0].album, "Album");
	EXPECT_DOUBLE_EQ(list.entries[0].seconds, 215.5);
	EXPECT_EQ(list.entries[1].title, "");
	EXPECT_EQ(list.entries[4].ref.subtrack, 2);                // only Arietta's own "meta"
	EXPECT_EQ(list.entries[4].ref.area, TrackRef::Area::Multichannel);
	EXPECT_EQ(list.entries[5].ref.subtrack, -1);
	// A drive of Windows, as an address.
	EXPECT_EQ(paths(parse_xspf("<playlist><trackList><track><location>file:///C:/Music/c%20d.flac</location></track></trackList></playlist>", "/lists")),
	          (std::vector<std::string>{"C:/Music/c d.flac"}));
	// The playlist's title is its own, not its first track's.
	EXPECT_EQ(parse_xspf("<playlist><trackList><track><location>a.flac</location><title>T</title></track></trackList></playlist>", "/l").name, "");
	// Of several locations, the first that is there.
	const fs::path dir = folder("xspf-locations");
	put(dir / "there.flac", "x");
	const PlaylistFile two = parse_xspf("<playlist><trackList><track><location>gone.flac</location><location>there.flac</location></track>"
	                                    "<track><location>gone.flac</location><location>also%20gone.flac</location></track></trackList></playlist>",
	                                    dir.generic_string());
	EXPECT_EQ(paths(two), (std::vector<std::string>{(dir / "there.flac").generic_string(), (dir / "gone.flac").generic_string()}));
	// What is not XSPF names nothing, and does no harm.
	EXPECT_TRUE(parse_xspf("#EXTM3U\na.flac\n", "/l").entries.empty());
	EXPECT_TRUE(parse_xspf("<playlist><trackList><track><location>a.flac", "/l").entries.empty());
}

TEST(Xspf, WrittenAndReadBack) {
	const std::string top = test_system::from_top("/music");
	PlaylistFile out;
	out.name = "Late & <Early>";
	out.entries.push_back({TrackRef{top + "/Some Folder/a#b%&ü:c.flac"}, "A <Song>", 215.5, "Nina & Co", "Album"});
	out.entries.push_back({TrackRef{"https://radio.example/live?x=1&y=2"}, "Some Radio", 0});
	TrackRef part{top + "/Album.flac"};
	part.from = 12.5;
	part.to = 40.25;
	out.entries.push_back({part, "Second", 27.75});
	out.entries.push_back({TrackRef{test_system::from_top("/elsewhere/far/away.flac")}, "", 0});
	const std::string text = format_xspf(out, top + "/Lists");
	EXPECT_NE(text.find("<title>Late &amp; &lt;Early&gt;</title>"), std::string::npos) << text;
	EXPECT_NE(text.find("<location>../Some%20Folder/a%23b%25%26%C3%BC%3Ac.flac</location>"), std::string::npos) << text;
	EXPECT_NE(text.find("<location>https://radio.example/live?x=1&amp;y=2</location>"), std::string::npos) << text;
	EXPECT_NE(text.find("<creator>Nina &amp; Co</creator>"), std::string::npos) << text;
	EXPECT_NE(text.find("<duration>215500</duration>"), std::string::npos) << text;
	EXPECT_NE(text.find("<meta rel=\"https://github.com/ariettaplayer/arietta/part\">from=12.5,to=40.25</meta>"), std::string::npos) << text;
	EXPECT_NE(text.find("<location>file://"), std::string::npos) << text;            // too far away: whole
	const PlaylistFile back = parse_xspf(text, top + "/Lists");
	EXPECT_EQ(back.name, out.name);
	ASSERT_EQ(back.entries.size(), out.entries.size());
	for (size_t i = 0; i < out.entries.size(); ++i) {
		EXPECT_EQ(back.entries[i].ref.path, out.entries[i].ref.path) << i;
		EXPECT_EQ(back.entries[i].title, out.entries[i].title) << i;
		EXPECT_EQ(back.entries[i].artist, out.entries[i].artist) << i;
		EXPECT_EQ(back.entries[i].album, out.entries[i].album) << i;
		EXPECT_DOUBLE_EQ(back.entries[i].seconds, out.entries[i].seconds) << i;
		EXPECT_DOUBLE_EQ(back.entries[i].ref.from, out.entries[i].ref.from) << i;
		EXPECT_DOUBLE_EQ(back.entries[i].ref.to, out.entries[i].ref.to) << i;
	}
	// M3U and PLS say artist and title as one.
	EXPECT_NE(format_m3u(out, top + "/Lists").find("#EXTINF:216,Nina & Co - A <Song>\n"), std::string::npos);
	// Written by the file's ending.
	const fs::path dir = folder("xspf-write");
	std::string error;
	for (const char* name : {"list.xspf", "list.pls", "list.m3u8"}) {
		const std::string file = (dir / name).generic_string();
		ASSERT_TRUE(write_playlist(file, out, &error)) << error;
		PlaylistFile read;
		ASSERT_TRUE(read_playlist(file, read, &error)) << error;
		EXPECT_EQ(paths(read), paths(out)) << name;
		EXPECT_DOUBLE_EQ(read.entries[2].ref.from, 12.5) << name;
	}
}
