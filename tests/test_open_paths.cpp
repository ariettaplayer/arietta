// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What becomes of the files, folders, playlists and cue sheets a listener hands over to be
// played: on files the tests write, read by the real helper program.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

#include "dolby_test_frames.h"
#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/source.h"
#include "library/open_paths.h"
#include "library/probe.h"
#include "library/scanner.h"
#include "sacd_test_image.h"
#include "tag_test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

Bytes song(const std::string& title, const std::string& artist, const std::string& album, int track) {
	return test_files::flac_tagged({{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album}, {"TRACKNUMBER", std::to_string(track)}});
}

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
	std::string at(const std::string& inside) const { return (root / inside).generic_string(); }
};

OpenedPaths open(Library* library, const Names& paths) {
	OpenOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 2;
	return open_paths(library, paths, options);
}

// A film: a Matroska file with a picture track and a 5.1 sound track of Dolby Digital frames.
// (The pictures are no real pictures; nothing here decodes them.)
void write_film(const std::string& path, const std::vector<Bytes>& frames) {
	AVFormatContext* oc = nullptr;
	ASSERT_GE(avformat_alloc_output_context2(&oc, nullptr, "matroska", path.c_str()), 0);
	AVStream* video = avformat_new_stream(oc, nullptr);
	video->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
	video->codecpar->codec_id = AV_CODEC_ID_MJPEG;
	video->codecpar->width = 16;
	video->codecpar->height = 16;
	video->time_base = {1, 1000};
	AVStream* audio = avformat_new_stream(oc, nullptr);
	audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
	audio->codecpar->codec_id = AV_CODEC_ID_AC3;
	audio->codecpar->sample_rate = 48000;
	av_channel_layout_from_mask(&audio->codecpar->ch_layout, AV_CH_LAYOUT_5POINT1);
	audio->time_base = {1, 48000};
	ASSERT_GE(avio_open(&oc->pb, path.c_str(), AVIO_FLAG_WRITE), 0);
	ASSERT_GE(avformat_write_header(oc, nullptr), 0);
	AVPacket* pkt = av_packet_alloc();
	const AVRational ms = {1, 1000}, samples = {1, 48000};
	int64_t shown = 0;
	for (size_t i = 0; i < frames.size(); ++i) {
		const int64_t at = (int64_t)i * 1536;
		while (av_rescale_q(shown, ms, samples) <= at) {         // a picture every 40 ms, in time with the sound
			std::vector<uint8_t> picture(64, 0x5A);
			av_new_packet(pkt, (int)picture.size());
			std::copy(picture.begin(), picture.end(), pkt->data);
			pkt->stream_index = video->index;
			pkt->pts = pkt->dts = av_rescale_q(shown, ms, video->time_base);
			pkt->duration = av_rescale_q(40, ms, video->time_base);
			pkt->flags = AV_PKT_FLAG_KEY;
			av_interleaved_write_frame(oc, pkt);
			shown += 40;
		}
		av_new_packet(pkt, (int)frames[i].size());
		std::copy(frames[i].begin(), frames[i].end(), pkt->data);
		pkt->stream_index = audio->index;
		pkt->pts = pkt->dts = av_rescale_q(at, samples, audio->time_base);
		pkt->duration = av_rescale_q(1536, samples, audio->time_base);
		pkt->flags = AV_PKT_FLAG_KEY;
		av_interleaved_write_frame(oc, pkt);
	}
	av_packet_free(&pkt);
	av_write_trailer(oc);
	avio_closep(&oc->pb);
	avformat_free_context(oc);
}

Names titles(const OpenedPaths& opened) {
	Names out;
	for (const QueueItem& q : opened.items) out.push_back(q.title);
	return out;
}

}  // namespace

TEST(OpenPaths, AFileOutsideAnyLibraryIsNamedByItsTags) {
	Place place("open-one");
	const std::string file = place.put("somewhere/a song.flac", song("The Title", "The Artist", "The Album (disc 2)", 3));
	const OpenedPaths opened = open(nullptr, {file});
	ASSERT_EQ(opened.items.size(), 1u);
	EXPECT_TRUE(opened.problems.empty());
	const QueueItem& q = opened.items[0];
	EXPECT_EQ(q.ref.path, file);
	EXPECT_EQ(q.ref.subtrack, -1);
	EXPECT_EQ(q.library_track, 0);
	EXPECT_EQ(q.title, "The Title");
	EXPECT_EQ(q.artist, "The Artist");
	EXPECT_EQ(q.album, "The Album");                    // as the library would call it
	EXPECT_GT(q.seconds, 0.0);
	EXPECT_EQ(opened.in_library, 0u);
}

TEST(OpenPaths, WhatTheTagsDoNotSayIsTakenFromTheNames) {
	Place place("open-names");
	const std::string file = place.put("Nina Example - Evenings (1971)/03 - Late.wav", test_files::wav(2, 44100, 16, Bytes(44100 * 4, 0)));
	const OpenedPaths opened = open(nullptr, {file});
	ASSERT_EQ(opened.items.size(), 1u);
	EXPECT_EQ(opened.items[0].title, "Late");
	EXPECT_EQ(opened.items[0].artist, "Nina Example");
	EXPECT_EQ(opened.items[0].album, "Evenings");
	EXPECT_NEAR(opened.items[0].seconds, 1.0, 0.01);
}

TEST(OpenPaths, AFolderIsItsMusicInTheOrderOfTheNamesAndTheRestIsPassedOver) {
	Place place("open-folder");
	place.put("album/02 second.flac", song("Second", "A", "B", 2));
	place.put("album/01 first.flac", song("First", "A", "B", 1));
	place.put("album/cover.jpg", Bytes(100, 7));
	place.put("album/notes.txt", std::string("words"));
	place.put("album/extras/03 third.flac", song("Third", "A", "B", 3));
	place.put("album/.hidden/00 not this.flac", song("Hidden", "A", "B", 9));
	const OpenedPaths opened = open(nullptr, {place.at("album")});
	EXPECT_EQ(titles(opened), (Names{"First", "Second", "Third"}));
	EXPECT_TRUE(opened.problems.empty());
	// Handed over one by one, as a file manager does with everything that was marked: the
	// picture and the text are passed over without a complaint.
	const OpenedPaths marked = open(nullptr, {place.at("album/cover.jpg"), place.at("album/02 second.flac"), place.at("album/notes.txt"), place.at("album/01 first.flac")});
	EXPECT_EQ(titles(marked), (Names{"Second", "First"}));
	EXPECT_EQ(marked.passed_over, 2u);
	EXPECT_TRUE(marked.problems.empty());
}

TEST(OpenPaths, WhatTheLibraryKnowsComesAsItsTrack) {
	Place place("open-known");
	place.put("music/Band/Record/01.flac", song("Known One", "Band", "Record", 1));
	place.put("music/Band/Record/02.flac", song("Known Two", "Band", "Record", 2));
	const std::string outside = place.put("elsewhere/x.flac", song("Stranger", "Other", "Thing", 1));
	Library lib(":memory:");
	lib.add_root(place.at("music"));
	ScanOptions scan_options;
	scan_options.helper = ARIETTA_PROBE_PATH;
	scan_options.workers = 2;
	scan(lib, scan_options);
	const std::vector<TrackRow> rows = lib.file_tracks(place.at("music/Band/Record/02.flac"));
	ASSERT_EQ(rows.size(), 1u);
	lib.set_rating(rows[0].id, 8);
	EXPECT_TRUE(lib.file_tracks(outside).empty());
	EXPECT_TRUE(lib.file_tracks(place.at("music/Band/Record/nothing.flac")).empty());

	const OpenedPaths opened = open(&lib, {place.at("music/Band/Record/02.flac"), outside, place.at("music/Band")});
	EXPECT_EQ(titles(opened), (Names{"Known Two", "Stranger", "Known One", "Known Two"}));
	EXPECT_EQ(opened.in_library, 3u);
	EXPECT_EQ(opened.items[0].library_track, rows[0].id);
	EXPECT_EQ(opened.items[3].library_track, rows[0].id);
	EXPECT_EQ(opened.items[1].library_track, 0);
	EXPECT_FALSE(opened.items[0].group.empty());        // its album, for shuffling by albums
	EXPECT_TRUE(opened.items[1].group.empty());
}

// Everything in an album's folder chosen in a file manager: each song once, and not again by its sheet
// and by its list. A list or a sheet alone, or one that names more, counts; and a list may name a sheet.
TEST(OpenPaths, AnAlbumsFilesWithItsSheetAndListAreEachSongOnce) {
	Place place("open-all-of-it");
	const std::string one = place.put("Album/01 One.flac", song("One", "Band", "Album", 1)), two = place.put("Album/02 Two.flac", song("Two", "Band", "Album", 2));
	const std::string three = place.put("Other/03 Three.flac", song("Three", "Band", "Other", 3));
	const std::string sheet = place.put("Album/Album.cue", std::string("FILE \"01 One.flac\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nFILE \"02 Two.flac\" WAVE\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n"));
	const std::string list = place.put("Album/Album.m3u", std::string("01 One.flac\n02 Two.flac\n")), log = place.put("Album/Album.log", std::string("a log"));
	const std::string more = place.put("Album/More.m3u", std::string("01 One.flac\n../Other/03 Three.flac\n"));
	EXPECT_EQ(titles(open(nullptr, {sheet, list, one, two, log})), (Names{"One", "Two"}));
	EXPECT_EQ(titles(open(nullptr, {sheet})), (Names{"One", "Two"}));
	EXPECT_EQ(titles(open(nullptr, {list})), (Names{"One", "Two"}));
	EXPECT_EQ(titles(open(nullptr, {two, more})), (Names{"Two", "One", "Three"}));
	EXPECT_EQ(titles(open(nullptr, {one, list})), (Names{"One", "One", "Two"}));
	const std::string of_sheet = place.put("Album/Sheet.m3u", std::string("Album.cue\nAlbum.cue\n"));
	const OpenedPaths opened = open(nullptr, {of_sheet});
	EXPECT_EQ(titles(opened), (Names{"One", "Two"}));
	EXPECT_TRUE(opened.problems.empty());
	// An album in one file: the sheet's tracks once, whichever comes first.
	std::mt19937 rng(8);
	Bytes pcm(4 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string image = place.put("Image/image.flac", test_files::flac_verbatim(2, 44100, pcm));
	const std::string cut = place.put("Image/image.cue", std::string("FILE \"image.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"A\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"B\"\nINDEX 01 00:02:00\n"));
	EXPECT_EQ(titles(open(nullptr, {image, cut})), (Names{"A", "B"}));
	EXPECT_EQ(titles(open(nullptr, {cut, image})), (Names{"A", "B"}));
}

TEST(OpenPaths, AnAlbumInOneFileComesAsTheTracksOfItsSheet) {
	Place place("open-cue");
	std::mt19937 rng(5);
	Bytes pcm(6 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string audio = place.put("The Two - Hits (1972)/hits.flac", test_files::flac_verbatim(2, 44100, pcm));
	const std::string sheet = place.put("The Two - Hits (1972)/hits.cue",
	                                    std::string("PERFORMER \"The Two\"\nTITLE \"Hits\"\nFILE \"hits.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\n"
	                                                "TRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:02:00\nTRACK 03 AUDIO\nTITLE \"Three\"\nINDEX 01 00:04:37\n"));
	for (const std::string& handed : {audio, sheet, place.at("The Two - Hits (1972)")}) {
		const OpenedPaths opened = open(nullptr, {handed});
		EXPECT_EQ(titles(opened), (Names{"One", "Two", "Three"})) << handed;
		ASSERT_EQ(opened.items.size(), 3u);
		EXPECT_EQ(opened.items[1].ref.path, audio);
		EXPECT_EQ(opened.items[1].ref.subtrack, 1);
		EXPECT_NEAR(opened.items[1].ref.from, 2.0, 1e-9);
		EXPECT_NEAR(opened.items[1].ref.to, 4.0 + 37.0 / 75.0, 1e-9);
		EXPECT_EQ(opened.items[1].artist, "The Two");
		EXPECT_EQ(opened.items[1].album, "Hits");
		EXPECT_TRUE(opened.problems.empty());
	}
}

// A sheet handed over is its tracks, whatever is known of its files otherwise: here the
// library read the album as one long track before there was a sheet.
TEST(OpenPaths, ASheetHandedOverIsItsTracksThoughTheLibraryKnowsTheFileAsOne) {
	Place place("open-cue-late");
	std::mt19937 rng(6);
	Bytes pcm(6 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string audio = place.put("music/Late - Sheet/album.flac", test_files::flac_verbatim(2, 44100, pcm));
	Library library(":memory:");
	library.add_root(place.at("music"));
	ScanOptions scan_options;
	scan_options.helper = ARIETTA_PROBE_PATH;
	scan_options.workers = 2;
	scan(library, scan_options);
	ASSERT_EQ(library.file_tracks(audio).size(), 1u);
	// The sheet comes later, under a name of its own, and is handed over. (The library has not looked again.)
	const std::string sheet = place.put("sheets/late.cue", std::string("PERFORMER \"Late\"\nTITLE \"Sheet\"\nFILE \"") + audio + "\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\n"
	                                                           "TRACK 02 AUDIO\nTITLE \"Two\"\nPERFORMER \"A Guest\"\nINDEX 01 00:02:00\nTRACK 03 AUDIO\nINDEX 01 00:04:00\n");
	const OpenedPaths opened = open(&library, {sheet});
	EXPECT_EQ(titles(opened), (Names{"One", "Two", "Track 3"}));
	ASSERT_EQ(opened.items.size(), 3u);
	EXPECT_EQ(opened.in_library, 0u);                    // the library's one long track is not one of them
	EXPECT_EQ(opened.items[0].artist, "Late");
	EXPECT_EQ(opened.items[1].artist, "A Guest");
	EXPECT_EQ(opened.items[1].album, "Sheet");
	EXPECT_EQ(opened.items[1].ref.path, audio);
	EXPECT_NEAR(opened.items[1].ref.from, 2.0, 1e-9);
	EXPECT_NEAR(opened.items[1].ref.to, 4.0, 1e-9);
	EXPECT_NEAR(opened.items[1].seconds, 2.0, 1e-9);
	EXPECT_NEAR(opened.items[2].seconds, 2.0, 0.01);     // to the end of the file, whose length the library knows
	EXPECT_TRUE(opened.problems.empty());
}

// A sheet opened counts, not the one that lies beside its file: one that has the file as one track, and one that cuts it a few
// sectors elsewhere.
TEST(OpenPaths, ASheetHandedOverCountsMoreThanTheOneBesideTheFile) {
	Place place("open-cue-two");
	std::mt19937 rng(8);
	Bytes pcm(5 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string audio = place.put("music/A - B/record.flac", test_files::flac_verbatim(2, 44100, pcm));
	place.put("music/A - B/record.cue", "TITLE \"Beside\"\nFILE \"record.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:02:00\n");
	const std::string single = place.put("sheets/single.cue", "TITLE \"Whole\"\nFILE \"" + audio + "\" WAVE\nTRACK 01 AUDIO\nTITLE \"All\"\nFLAGS PRE\nINDEX 01 00:00:00\n");
	const std::string other = place.put("sheets/other.cue", "TITLE \"Other\"\nFILE \"" + audio + "\" WAVE\nTRACK 01 AUDIO\nTITLE \"Uno\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Due\"\nINDEX 01 00:02:03\n");
	Library library(":memory:");
	library.add_root(place.at("music"));
	ScanOptions scan_options;
	scan_options.helper = ARIETTA_PROBE_PATH;
	scan_options.workers = 2;
	scan(library, scan_options);
	ASSERT_EQ(library.file_tracks(audio).size(), 2u);
	for (Library* known : {(Library*)nullptr, &library}) {
		SCOPED_TRACE(known ? "in the library" : "not in it");
		const OpenedPaths one = open(known, {single});
		EXPECT_EQ(titles(one), Names{"All"});
		ASSERT_EQ(one.items.size(), 1u);
		EXPECT_EQ(one.items[0].ref.path, audio);
		EXPECT_LE(one.items[0].ref.to, 0);
		EXPECT_EQ(one.items[0].album, "Whole");
		EXPECT_NEAR(one.items[0].seconds, 5.0, 0.01);
		EXPECT_TRUE(open_source(one.items[0].ref)->emphasised());
		const OpenedPaths two = open(known, {other});
		ASSERT_EQ(two.items.size(), 2u);
		EXPECT_NEAR(two.items[0].ref.to, 2.04, 1e-9);
		EXPECT_NEAR(two.items[1].ref.from, 2.04, 1e-9);
	}
}

// An album in a file per track with a sheet in the form that names a track under one file and
// begins it in the next (cue.cpp): every file, in the sheet's order, named by its own tags.
TEST(OpenPaths, ASheetOfAFilePerTrackIsEveryFile) {
	Place place("open-cue-files");
	place.put("rip/01 - One.flac", song("One", "The Four", "Pauses", 1));
	place.put("rip/02 - Two.flac", song("Two", "The Four", "Pauses", 2));
	place.put("rip/03 - Three.flac", song("Three", "The Four", "Pauses", 3));
	// The sheet names the files the ripper wrote; they have become FLAC since.
	const std::string sheet = place.put("rip/Pauses.cue", "TITLE \"Pauses\"\nFILE \"01 - One.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 00 03:58:20\n"
	                                                      "FILE \"02 - Two.wav\" WAVE\n    INDEX 01 00:00:00\n  TRACK 03 AUDIO\n    INDEX 00 02:10:00\n"
	                                                      "FILE \"03 - Three.wav\" WAVE\n    INDEX 01 00:00:00\n  TRACK 04 AUDIO\n    INDEX 00 03:00:00\n"
	                                                      "FILE \"04 - Gone.wav\" WAVE\n    INDEX 01 00:00:00\n");
	const OpenedPaths opened = open(nullptr, {sheet});
	EXPECT_EQ(titles(opened), (Names{"One", "Two", "Three"}));
	ASSERT_EQ(opened.items.size(), 3u);
	EXPECT_EQ(opened.items[2].ref.path, place.at("rip/03 - Three.flac"));
	EXPECT_EQ(opened.items[2].ref.subtrack, -1);         // a file, not a part of one
	ASSERT_EQ(opened.problems.size(), 1u);               // and the one that is gone is said
	EXPECT_EQ(opened.problems[0].second, "is not there");
}

TEST(OpenPaths, ADiscImageComesAsItsStereoTracks) {
	sacd_test::ImageSpec stereo, surround;
	stereo.tracks = {{2, 4, "Disc One"}, {6, 4, "Disc Two"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	stereo.album_title = "On Disc";
	stereo.album_artist = "Disc Artist";
	surround.channels = 6;
	surround.tracks = stereo.tracks;
	surround.frames.assign(10, std::vector<uint8_t>(4704 * 6, 0x69));
	const sacd_test::Image image = sacd_test::write_image("open-disc.iso", stereo, &surround);
	const OpenedPaths opened = open(nullptr, {image.path});
	EXPECT_EQ(titles(opened), (Names{"Disc One", "Disc Two"}));
	ASSERT_EQ(opened.items.size(), 2u);
	EXPECT_EQ(opened.items[1].ref.subtrack, 1);
	EXPECT_EQ(opened.items[1].ref.area, TrackRef::Area::Stereo);
	EXPECT_EQ(opened.items[1].album, "On Disc");
	EXPECT_EQ(opened.items[1].artist, "Disc Artist");
}

TEST(OpenPaths, APlaylistFileIsWhatItNamesInItsOrder) {
	Place place("open-list");
	place.put("music/b.flac", song("Bee", "A", "B", 2));
	place.put("music/a.flac", song("Ay", "A", "B", 1));
	sacd_test::ImageSpec stereo;
	stereo.tracks = {{2, 4, "Disc One"}, {6, 4, "Disc Two"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	const sacd_test::Image image = sacd_test::write_image("open-list-disc.iso", stereo);
	const std::string list = place.put("lists/evening.m3u8", "#EXTM3U\n../music/b.flac\n#ARIETTA:track=2\n" + image.path + "\n../music/gone.flac\n../music/a.flac\nhttp://example.org/stream\n");
	const OpenedPaths opened = open(nullptr, {list});
	EXPECT_EQ(titles(opened), (Names{"Bee", "Disc Two", "Ay", "example.org"}));   // the address: a station
	ASSERT_EQ(opened.problems.size(), 1u);
	EXPECT_EQ(opened.problems[0].first, place.at("music/gone.flac"));
	EXPECT_EQ(opened.problems[0].second, "is not there");
	EXPECT_EQ(opened.passed_over, 0u);
	EXPECT_EQ(opened.items.back().ref.path, "http://example.org/stream");
}

// Stations: an address handed over as it is, the stations of a station file (.pls) and of a
// playlist, each named as its list names it, in their places among files.
TEST(OpenPaths, StationsByTheirAddressesAndFromStationFiles) {
	Place place("open-stations");
	place.put("music/a.flac", song("Ay", "A", "B", 1));
	const std::string pls = place.put("Two Stations.pls", "[playlist]\nNumberOfEntries=2\nFile1=http://one.example/live\nTitle1=Radio One\nFile2=https://two.example/x.mp3\nVersion=2\n");
	const std::string m3u = place.put("mixed.m3u", "#EXTM3U\n#EXTINF:-1,Radio Three\nhttp://three.example/stream\nmusic/a.flac\n");
	const OpenedPaths opened = open(nullptr, {"https://zero.example:8000/live", pls, m3u});
	EXPECT_EQ(titles(opened), (Names{"zero.example:8000", "Radio One", "two.example", "Radio Three", "Ay"}));
	ASSERT_EQ(opened.items.size(), 5u);
	EXPECT_EQ(opened.items[0].ref.path, "https://zero.example:8000/live");
	EXPECT_EQ(opened.items[1].ref.path, "http://one.example/live");
	EXPECT_EQ(opened.items[1].album, "Internet radio");
	EXPECT_EQ(opened.items[3].ref.path, "http://three.example/stream");
	EXPECT_TRUE(opened.problems.empty());
	// A playlist that names nothing says so.
	const std::string empty = place.put("none.pls", "[playlist]\nNumberOfEntries=0\n");
	const OpenedPaths nothing = open(nullptr, {empty});
	EXPECT_TRUE(nothing.items.empty());
	ASSERT_EQ(nothing.problems.size(), 1u);
	EXPECT_EQ(nothing.problems[0].second, "names nothing Arietta plays");
	// And the player's own way through paths (the command line) takes them too.
	EXPECT_EQ(expand_path("https://zero.example/live").size(), 1u);
	const std::vector<TrackRef> from_pls = expand_path(pls);
	ASSERT_EQ(from_pls.size(), 2u);
	EXPECT_EQ(from_pls[1].path, "https://two.example/x.mp3");
	const std::vector<TrackRef> from_m3u = expand_path(m3u);
	ASSERT_EQ(from_m3u.size(), 2u);
	EXPECT_EQ(from_m3u[0].path, "http://three.example/stream");
}

TEST(OpenPaths, WhatCannotBeReadIsSaidAndTheRestStillComes) {
	Place place("open-bad");
	const std::string good = place.put("good.flac", song("Good", "A", "B", 1));
	const std::string bad = place.put("bad.flac", Bytes(5000, 0x55));
	const OpenedPaths opened = open(nullptr, {bad, good, place.at("nowhere.flac")});
	EXPECT_EQ(titles(opened), (Names{"Good"}));
	ASSERT_EQ(opened.problems.size(), 2u);
	EXPECT_EQ(opened.problems[0].first, place.at("nowhere.flac"));
	EXPECT_EQ(opened.problems[1].first, bad);
	EXPECT_FALSE(opened.problems[1].second.empty());
}

TEST(OpenPaths, StopsWhenTold) {
	Place place("open-stop");
	for (int i = 0; i < 12; ++i) place.put("many/" + std::to_string(10 + i) + ".flac", song("T" + std::to_string(i), "A", "B", i + 1));
	OpenOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 1;
	int asked = 0;
	options.cancelled = [&] { return ++asked > 3; };
	const OpenedPaths opened = open_paths(nullptr, {place.at("many")}, options);
	EXPECT_TRUE(opened.cancelled);
	EXPECT_TRUE(opened.items.empty());
}

// A film handed over by name is its sound: decoded, or handed to a receiver as the stream it holds.
// A folder with a film in it gives its music only, as the library's scan does.
TEST(OpenPaths, AFilmNamedByItselfIsItsSound) {
	Place place("open-film");
	const std::vector<Bytes> frames = dolby_test::frames(false, 2.0, 61);
	const std::string film = place.at("films/A Film (2020).mkv");
	fs::create_directories(fs::path(film).parent_path());
	write_film(film, frames);
	place.put("films/a song.flac", song("A Song", "Somebody", "Something", 1));
	EXPECT_TRUE(is_video_file(film));
	EXPECT_FALSE(is_audio_file(film));
	OpenedPaths opened = open(nullptr, {film});
	ASSERT_EQ(opened.items.size(), 1u);
	EXPECT_TRUE(opened.problems.empty());
	EXPECT_EQ(opened.items[0].ref.path, film);
	EXPECT_NEAR(opened.items[0].seconds, frames.size() * 1536 / 48000.0, 0.05);
	opened = open(nullptr, {place.at("films")});
	EXPECT_EQ(titles(opened), (Names{"A Song"}));
	// Played: the sound track, decoded; and to a receiver, its frames in bursts.
	const std::unique_ptr<Source> src = open_source({film});
	EXPECT_EQ(src->format().channels, 6u);
	EXPECT_EQ(src->coded_stream().coding, Coding::Ac3);
	const std::unique_ptr<Source> stream = open_bitstream({film}, *src);
	BurstPacker packer(Coding::Ac3);
	Bytes expected, heard;
	for (const Bytes& f : frames) packer.put(f.data(), f.size(), expected);
	packer.finish(expected);
	uint8_t piece[8192];
	for (size_t n; (n = stream->read(piece, sizeof piece)) > 0;) heard.insert(heard.end(), piece, piece + n);
	EXPECT_EQ(heard, expected);
}
