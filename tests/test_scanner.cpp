// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Reading files for the library and scanning folders: on files the tests write, with the real
// helper program and with one that misbehaves on demand (fake_probe.cpp).
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <tuple>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <unistd.h>

#include "engine/version.h"
#include "engine/dvd_image.h"
#include "library/bluray.h"
#include "engine/game_music.h"
#include "engine/helper_process.h"
#include "engine/m3u.h"
#include "engine/numbers.h"
#include "engine/source.h"
#include "library/convert.h"
#include "library/cover.h"
#include "library/loudness_job.h"
#include "library/names_job.h"
#include "library/db.h"
#include "library/file_signature.h"
#include "library/guess.h"
#include "engine/ffmpeg_source.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/scanner.h"
#include "library/tags.h"
#include "game_music_files.h"
#include "sacd_test_image.h"
#include "tag_test_files.h"
#include "portable.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

Bytes song(const std::string& title, const std::string& artist, const std::string& album, int track, const std::string& extra = "") {
	test_files::Fields fields = {{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album}, {"TRACKNUMBER", std::to_string(track)}, {"ALBUMARTIST", artist}, {"DATE", "1980"}};
	if (!extra.empty()) fields.emplace_back("COMMENT", extra);
	return test_files::flac_tagged(fields);
}

// Three seconds of a mono recording that begins and ends in 100 KiB of digital silence, its middle
// a sound of its own for each take: two takes are the same length and alike at both ends. With
// `info`, the texts recording programs write at its end (title INAM, artist IART, album IPRD).
Bytes recording(int take, const test_files::Fields& info = {}) {
	Bytes samples(2 * 44100 * 3, 0);
	std::mt19937 noise((unsigned)take);
	for (size_t i = 100 * 1024; i + 100 * 1024 < samples.size(); ++i) samples[i] = (uint8_t)noise();
	Bytes f = test_files::wav(1, 44100, 16, samples);
	if (info.empty()) return f;
	Bytes list;
	test_files::put_text(list, "INFO");
	for (const auto& [id, value] : info) {
		test_files::put_text(list, id.c_str());
		test_files::put_le(list, value.size() + 1, 4);
		list.insert(list.end(), value.begin(), value.end());
		list.push_back(0);
		if ((value.size() + 1) & 1) list.push_back(0);
	}
	test_files::put_text(f, "LIST");
	test_files::put_le(f, list.size(), 4);
	f.insert(f.end(), list.begin(), list.end());
	const uint32_t riff = (uint32_t)f.size() - 8;
	for (int i = 0; i < 4; ++i) f[4 + i] = (uint8_t)(riff >> (8 * i));
	return f;
}

// A folder of the test's own, with a library beside it.
struct Tree {
	fs::path root;
	std::string file;                  // of the library; ":memory:" unless something is to be done to it from outside
	Library lib;
	int64_t id = 0;
	int tick = 0;
	explicit Tree(const std::string& name, const std::string& library = ":memory:") : file(library), lib(file) {
		root = test_files::temp_dir() / name;
		fs::remove_all(root);
		fs::create_directories(root);
		id = lib.add_root(root.generic_string());
	}
	// Writes a file; each one gets a time of its own, so that a file written twice is seen as changed.
	void put(const std::string& inside, const Bytes& data) {
		const fs::path path = root / inside;
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
		// Times a little apart, as the scan compares them (from a month ago: a time before 1970
		// is not kept everywhere, and a file's clock begins in 1601 on Windows).
		static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
		fs::last_write_time(path, base + std::chrono::seconds(10 * ++tick));
	}
	ScanResult scan(const std::string& helper = ARIETTA_PROBE_PATH, double seconds_per_file = 120) {
		ScanOptions options;
		options.helper = helper;
		options.workers = 2;
		options.seconds_per_file = seconds_per_file;
		return arietta::scan(lib, options);
	}
	// As if a file's signature had been noted by an earlier Arietta.
	void sign_as(const std::string& name, const std::string& signature) {
		Db(file).prepare("UPDATE files SET signature = ? WHERE name = ?").bind(1, signature).bind(2, name).run();
	}
	Names track_titles() {
		Names out;
		for (const AlbumRow& a : lib.albums())
			for (const TrackRow& t : lib.album_tracks(a.id)) out.push_back(t.title);
		return out;
	}
	int64_t track_id(const std::string& title) {
		for (const TrackRow& t : lib.search(title).tracks)
			if (t.title == title) return t.id;
		return 0;
	}
	void fill() {
		put("Blondie/Autoamerican/01 Europa.flac", song("Europa", "Blondie", "Autoamerican", 1));
		put("Blondie/Autoamerican/02 Live It Up.flac", song("Live It Up", "Blondie", "Autoamerican", 2));
		put("Blondie/Autoamerican/03 Here's Looking at You.flac", song("Here's Looking at You", "Blondie", "Autoamerican", 3));
		put("Talking Heads/Remain in Light/01.flac", song("Born Under Punches", "Talking Heads", "Remain in Light", 1));
		put("Talking Heads/Remain in Light/02.flac", song("Crosseyed and Painless", "Talking Heads", "Remain in Light", 2));
	}
};

}  // namespace

// Minimal ISO 9660 directory records with the same title data split across two
// extents. A chapter may cross the split, but never the end of the media.
TEST(Probe, DvdTracksStayInsideTheTitleSet) {
	constexpr size_t block = 2048;
	for (const bool audio : {true, false}) {
		Bytes bytes(40 * block);
		const auto put = [&](size_t p, std::string_view text) { std::copy(text.begin(), text.end(), bytes.begin() + p); };
		const auto number = [&](size_t p, unsigned value, int width = 4) {
			for (int i = 0; i < width; ++i) bytes[p + width - 1 - i] = (uint8_t)(value >> (8 * i));
		};
		const auto row = [&](size_t p, const std::string& name, unsigned at, unsigned blocks, uint8_t flags) {
			bytes[p] = 64;
			number(p + 6, at);
			number(p + 14, blocks * block);
			bytes[p + 25] = flags;
			bytes[p + 32] = (uint8_t)name.size();
			put(p + 33, name);
		};
		put(16 * block, "\1CD001\1");
		number(16 * block + 130, block, 2);
		row(16 * block + 156, ".", 18, 1, 2);
		row(18 * block, audio ? "AUDIO_TS" : "VIDEO_TS", 19, 1, 2);
		row(19 * block, audio ? "ATS_01_0.IFO;1" : "VTS_01_0.IFO;1", 20, 2, 0);
		const std::string name = audio ? "ATS_01_1.AOB;1" : "VTS_01_1.VOB;1";
		row(19 * block + 64, name, 22, 3, 128);
		row(19 * block + 128, name, 25, 5, 0);
		put(20 * block, audio ? "DVDAUDIO-ATS" : "DVDVIDEO-VTS");
		number(20 * block + 0xcc, 1);
		const size_t table = 21 * block;
		size_t last = 0;
		if (audio) {
			number(table, 2, 2);
			for (size_t i = 0; i < 2; ++i) {
				const size_t title = table + 24 + i * 64;
				number(table + 12 + i * 8, (unsigned)(title - table));
				bytes[title + 2] = bytes[title + 3] = 1;
				number(title + 12, 36, 2);
				number(title + 40, (unsigned)i * 4);
				last = title + 44;
				number(last, (unsigned)i * 4 + 3);
			}
		} else {
			number(table, 1, 2);
			number(table + 12, 16);
			const size_t pgc = table + 16;
			bytes[pgc + 2] = bytes[pgc + 3] = 2;
			number(pgc + 230, 236, 2);
			number(pgc + 232, 240, 2);
			bytes[pgc + 236] = 1;
			bytes[pgc + 237] = 2;
			number(pgc + 260, 3);
			number(pgc + 272, 4);
			last = pgc + 284;
			number(last, 7);
		}
		const auto path = test_files::write_file("titles.iso", bytes);
		const auto parts = dvd_parts(path);
		ASSERT_EQ(parts.size(), 2u);
		EXPECT_EQ(parts[0].start, 22 * block);
		EXPECT_EQ(parts[0].end, 26 * block);
		EXPECT_EQ(parts[1].start, parts[0].end);
		EXPECT_EQ(parts[1].end, 30 * block);
		EXPECT_EQ(expand_path(path).size(), 2u);
		number(last, 8);
		EXPECT_TRUE(dvd_parts(test_files::write_file("overrun.iso", bytes)).empty());
		number(last, 7);
		number(table + 12, 0xffffffffu);
		EXPECT_TRUE(dvd_parts(test_files::write_file("bad-pointer.iso", bytes)).empty());
	}
}

// A DVD-Video title set whose VOB is a program stream of LPCM, as a disc has it: two programs
// of 100 packs each. Each plays as its own track, every sample in order, and the second begins
// where the first ended. Nothing else decodes a DVD part, and FFmpeg needs its subfile protocol
// and its program stream reader for it (packaging/ffmpeg/configure.sh carries both).
// The same packs in a DVD-Audio title set are LPCM with DVD-Video's header, which is what
// FFmpeg before 9 takes every DVD-Audio LPCM for: refused, never played as noise.
TEST(Probe, DvdChaptersPlayEverySample) {
	constexpr size_t block = 2048, packs = 200, per_pack = 480;
	for (const bool audio : {false, true}) {
		Bytes bytes((22 + packs) * block);
		const auto put = [&](size_t p, std::string_view text) { std::copy(text.begin(), text.end(), bytes.begin() + p); };
		const auto number = [&](size_t p, unsigned value, int width = 4) {
			for (int i = 0; i < width; ++i) bytes[p + width - 1 - i] = (uint8_t)(value >> (8 * i));
		};
		const auto row = [&](size_t p, const std::string& name, unsigned at, unsigned blocks, uint8_t flags) {
			bytes[p] = 64;
			number(p + 6, at);
			number(p + 14, blocks * block);
			bytes[p + 25] = flags;
			bytes[p + 32] = (uint8_t)name.size();
			put(p + 33, name);
		};
		put(16 * block, "\1CD001\1");
		number(16 * block + 130, block, 2);
		row(16 * block + 156, ".", 18, 1, 2);
		row(18 * block, audio ? "AUDIO_TS" : "VIDEO_TS", 19, 1, 2);
		row(19 * block, audio ? "ATS_01_0.IFO;1" : "VTS_01_0.IFO;1", 20, 2, 0);
		row(19 * block + 64, audio ? "ATS_01_1.AOB;1" : "VTS_01_1.VOB;1", 22, packs, 0);
		put(20 * block, audio ? "DVDAUDIO-ATS" : "DVDVIDEO-VTS");
		number(20 * block + 0xcc, 1);
		const size_t table = 21 * block;
		if (audio) {
			number(table, 2, 2);
			for (unsigned i = 0; i < 2; ++i) {
				const size_t title = table + 24 + i * 64;
				number(table + 12 + i * 8, (unsigned)(title - table));
				bytes[title + 2] = bytes[title + 3] = 1;
				number(title + 12, 36, 2);
				number(title + 40, i * (unsigned)packs / 2);
				number(title + 44, (i + 1) * (unsigned)packs / 2 - 1);
			}
		} else {
			const size_t pgc = table + 16;
			number(table, 1, 2);
			number(table + 12, 16);
			bytes[pgc + 2] = bytes[pgc + 3] = 2;
			number(pgc + 230, 236, 2);
			number(pgc + 232, 240, 2);
			bytes[pgc + 236] = 1;
			bytes[pgc + 237] = 2;
			number(pgc + 240 + 8, 0);
			number(pgc + 240 + 20, packs / 2 - 1);
			number(pgc + 264 + 8, packs / 2);
			number(pgc + 264 + 20, packs - 1);
		}
		// Each pack: an MPEG-2 pack header, then private stream 1 with substream 0xA0 (LPCM),
		// 16 bits, 48 kHz, two channels, big-endian samples counting up on the left, down on the right.
		for (size_t k = 0; k < packs; ++k) {
			const size_t at = (22 + k) * block;
			const uint8_t head[] = {0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 0x01, 0x89, 0xC3, 0xF8};
			std::copy(std::begin(head), std::end(head), bytes.begin() + at);
			const uint64_t pts = 90000 + 900 * k;
			const uint8_t pes[] = {0, 0, 1, 0xBD, 0, 0, 0x81, 0x80, 5,
			                       (uint8_t)(0x21 | ((pts >> 29) & 0x0E)), (uint8_t)(pts >> 22), (uint8_t)(0x01 | ((pts >> 14) & 0xFE)),
			                       (uint8_t)(pts >> 7), (uint8_t)(0x01 | ((pts << 1) & 0xFE)),
			                       0xA0, 1, 0, 4, 0x00, 0x01, 0x80};
			std::copy(std::begin(pes), std::end(pes), bytes.begin() + at + 14);
			number(at + 14 + 4, (unsigned)(sizeof pes - 6 + per_pack * 4), 2);
			for (size_t i = 0; i < per_pack; ++i) {
				const unsigned n = (unsigned)(k * per_pack + i) % 30000;
				number(at + 14 + sizeof pes + 4 * i, n, 2);
				number(at + 14 + sizeof pes + 4 * i + 2, (unsigned)(uint16_t)-(int)n, 2);
			}
		}
		const auto path = test_files::write_file(audio ? "audio-chapters.iso" : "chapters.iso", bytes);
		const auto parts = dvd_parts(path);
		ASSERT_EQ(parts.size(), 2u);
		if (audio) {
			EXPECT_THROW(open_source({path, 0}), SourceError);
			continue;
		}
		size_t next = 0;
		for (int part = 0; part < 2; ++part) {
			std::unique_ptr<Source> source;
			ASSERT_NO_THROW(source = open_source({path, part}));
			ASSERT_EQ(source->format().rate, 48000u);
			ASSERT_EQ(source->format().channels, 2u);
			ASSERT_EQ(source->format().bits, 16u);
			std::vector<uint8_t> all, piece(65536);
			while (const size_t n = source->read(piece.data(), piece.size())) all.insert(all.end(), piece.begin(), piece.begin() + n);
			ASSERT_EQ(all.size(), packs / 2 * per_pack * 4) << "part " << part;
			for (size_t i = 0; i < all.size() / 4; ++i, ++next) {
				const int16_t left = (int16_t)(all[4 * i] | all[4 * i + 1] << 8), right = (int16_t)(all[4 * i + 2] | all[4 * i + 3] << 8);
				ASSERT_EQ(left, (int16_t)(next % 30000)) << "part " << part << ", frame " << i;
				ASSERT_EQ(right, (int16_t)-(int)(next % 30000)) << "part " << part << ", frame " << i;
			}
		}
	}
}

TEST(Scanner, BluRayAlbumFollowsThePlaylistAndOmitsTheMenu) {
	Tree tree("scan-bluray");
	const std::string base = "Band - Concert (2020)/BDMV/";
	for (const char* name : {"00001", "00002", "00003"})
		tree.put(base + "STREAM/" + name + ".m2ts", test_files::wav(1, 8000, 16, Bytes(16000)));
	Bytes list(140);
	const auto put = [&](size_t p, std::string_view text) { std::copy(text.begin(), text.end(), list.begin() + p); };
	put(0, "MPLS0200");
	list[11] = 40;
	list[15] = 100;
	list[47] = 2;
	list[51] = list[73] = 20;
	put(52, "00002M2TS");
	put(74, "00001M2TS");
	list[71] = list[93] = 1;
	list[105] = 2;
	list[107] = list[121] = list[123] = 1;
	tree.put(base + "PLAYLIST/00001.mpls", list);
	put(74, "00002M2TS");          // a looping menu
	tree.put(base + "PLAYLIST/00002.mpls", list);
	list[8] = 255;                  // an offset beyond the file
	tree.put(base + "PLAYLIST/00003.mpls", list);
	const auto clips = bluray_tracks(tree.root / base / "STREAM");
	ASSERT_EQ(clips.size(), 2u);
	const auto ordered = ordered_bluray_tracks(tree.root / base / "STREAM/");
	ASSERT_EQ(ordered.size(), 2u);
	EXPECT_TRUE(ordered.front().ends_with("00002.m2ts"));
	EXPECT_EQ(clips.at("00002.m2ts").number, 1);
	EXPECT_EQ(clips.at("00001.m2ts").number, 2);
	EXPECT_EQ(tree.scan().found, 2u);
	ASSERT_EQ(tree.lib.albums().size(), 1u);
	EXPECT_EQ(tree.lib.albums().front().title, "Concert [Blu-ray 00001]");
	EXPECT_EQ(tree.scan().unchanged, 2u);
}

TEST(Probe, ReadsEveryKindOfFile) {
	using namespace test_files;
	FileRecord r = probe_file(write_file("probe.flac", flac_with({{4, vorbis_comments({{"TITLE", "A"}, {"ARTIST", "B"}, {"ALBUM", "C"}})}, {6, flac_picture(3, "image/png", "", {1, 2, 3})}})));
	ASSERT_EQ(r.tracks.size(), 1u);
	EXPECT_EQ(r.problem, "");
	EXPECT_EQ(r.tracks[0].subtrack, -1);
	EXPECT_EQ(r.tracks[0].tags.title, "A");
	EXPECT_EQ(r.tracks[0].audio.format, "FLAC");
	EXPECT_TRUE(r.has_picture);
	r = probe_file(write_file("probe.mp3", mp3_tagged(id3_tag({id3_text("TIT2", {"Em"}), id3_text("TPE1", {"Pe"})}))));
	ASSERT_EQ(r.tracks.size(), 1u);
	EXPECT_EQ(r.tracks[0].tags.title, "Em");
	EXPECT_FALSE(r.has_picture);
	r = probe_file(write_file("probe.dsf", dsf_tagged(id3_tag({id3_text("TIT2", {"Dee"})}))));
	ASSERT_EQ(r.tracks.size(), 1u);
	EXPECT_EQ(r.tracks[0].audio.bits, 1);
	// A file under the wrong name is still found by what is in it.
	r = probe_file(write_file("really-flac.mka", flac_tagged({{"TITLE", "Misnamed"}})));
	ASSERT_EQ(r.tracks.size(), 1u) << r.problem;
	EXPECT_EQ(r.tracks[0].audio.rate, 44100);
	EXPECT_NEAR(r.tracks[0].audio.seconds, 2000 / 44100.0, 0.01);
	// What cannot be read says why, and nothing else.
	Bytes junk(3000);
	for (size_t i = 0; i < junk.size(); ++i) junk[i] = (uint8_t)(i * 101 + 3);
	r = probe_file(write_file("junk.ac3", junk));
	EXPECT_TRUE(r.tracks.empty());
	EXPECT_FALSE(r.problem.empty());
	r = probe_file(write_file("data.iso", Bytes(3000000, 1)));
	EXPECT_TRUE(r.tracks.empty());
	EXPECT_EQ(r.problem, "not an SACD image or a supported DVD title set");
	r = probe_file((temp_dir() / "nothing-here.flac").generic_string());
	EXPECT_FALSE(r.problem.empty());

	EXPECT_TRUE(is_audio_file("a.FLAC"));
	EXPECT_TRUE(is_audio_file("Disc.Iso"));
	EXPECT_TRUE(is_audio_file("x.y.dsf"));
	EXPECT_FALSE(is_audio_file("cover.jpg"));
	EXPECT_FALSE(is_audio_file("flac"));
	EXPECT_FALSE(is_audio_file("notes.txt"));
}

// A tracker's module (MOD, XM, IT, S3M...), where FFmpeg can play it: taken into the library,
// named after its kind, with the name it gives itself and the length its reader works out.
TEST(Probe, ATrackersModule) {
	if (!tracker_modules_play()) GTEST_SKIP() << "this FFmpeg is built without libopenmpt";
	EXPECT_TRUE(is_audio_file("Song.MOD"));
	EXPECT_TRUE(is_audio_file("tune.xm"));
	EXPECT_TRUE(is_audio_file("a.s3m"));
	EXPECT_FALSE(is_audio_file("module.txt"));
	FileRecord r = probe_file(test_files::write_file("probe-module.mod", test_files::tracker_module("Probe Module")));
	ASSERT_EQ(r.tracks.size(), 1u) << r.problem;
	EXPECT_EQ(r.tracks[0].tags.title, "Probe Module");
	EXPECT_EQ(r.tracks[0].audio.format, "MOD");
	EXPECT_NEAR(r.tracks[0].audio.seconds, 1.92, 0.05);
	EXPECT_EQ(r.tracks[0].audio.channels, 2);
	EXPECT_FALSE(r.tracks[0].audio.lossless);
}

// A disc with a stereo and a multichannel area: every track of both, the multichannel ones marked
// as another form of the same music.
TEST(Probe, DiscImageWithTwoAreas) {
	sacd_test::ImageSpec stereo, surround;
	stereo.tracks = {{2, 4, "First", "", "A Composer", "GBAAA0300001", 5}, {6, 4, "Second", "A Guest"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	stereo.album_title = "The Album";
	stereo.album_artist = "The Artist";
	stereo.album_publisher = "The Label";
	stereo.disc_catalog = "CAT 1";
	stereo.year = 2004;
	stereo.month = 3;
	stereo.set_size = 2;
	stereo.set_number = 2;
	surround.channels = 6;
	surround.tracks = {{2, 4, "First"}, {6, 4, "Second"}};
	surround.frames.assign(10, std::vector<uint8_t>(4704 * 6, 0x69));
	const sacd_test::Image image = sacd_test::write_image("two-areas.iso", stereo, &surround);
	const FileRecord r = probe_file(image.path);
	ASSERT_EQ(r.problem, "");
	ASSERT_EQ(r.tracks.size(), 4u);
	const TrackRecord& first = r.tracks[0];
	EXPECT_EQ(first.subtrack, 0);
	EXPECT_EQ(first.area, 0);
	EXPECT_FALSE(first.alternate);
	EXPECT_EQ(first.tags.title, "First");
	EXPECT_EQ(first.tags.artists, (Names{"The Artist"}));
	EXPECT_EQ(first.tags.album, "The Album");
	EXPECT_EQ(first.tags.album_artists, (Names{"The Artist"}));
	EXPECT_EQ(first.tags.composers, (Names{"A Composer"}));
	EXPECT_EQ(first.tags.genres, (Names{"Classical"}));
	EXPECT_EQ(first.tags.date, "2004-03");
	EXPECT_EQ(first.tags.track, 1);
	EXPECT_EQ(first.tags.track_total, 2);
	EXPECT_EQ(first.tags.disc, 2);
	EXPECT_EQ(first.tags.disc_total, 2);
	EXPECT_EQ(first.tags.label, "The Label");
	EXPECT_EQ(first.tags.catalog_number, "CAT 1");
	EXPECT_EQ(first.isrc, "GBAAA0300001");
	EXPECT_EQ(first.audio.format, "SACD");
	EXPECT_EQ(first.audio.channels, 2);
	EXPECT_EQ(first.audio.rate, 2822400);
	EXPECT_NEAR(first.audio.seconds, 4 / 75.0, 1e-9);
	EXPECT_EQ(r.tracks[1].tags.artists, (Names{"A Guest"}));
	const TrackRecord& other = r.tracks[3];
	EXPECT_EQ(other.subtrack, 1);
	EXPECT_EQ(other.area, 1);
	EXPECT_TRUE(other.alternate);
	EXPECT_EQ(other.audio.channels, 6);
	EXPECT_EQ(other.tags.title, "Second");

	// A disc with a multichannel area only: those tracks are the music, not another form of it.
	const FileRecord only = probe_file(sacd_test::write_image("surround-only.iso", surround).path);
	ASSERT_EQ(only.tracks.size(), 2u);
	EXPECT_EQ(only.tracks[0].area, 1);
	EXPECT_FALSE(only.tracks[0].alternate);
}

TEST(Probe, RecordsTravelAsBytes) {
	FileRecord in;
	in.size = 123456789012;
	in.mtime = -5;
	in.has_picture = true;
	for (int i = 0; i < 2; ++i) {
		TrackRecord t;
		t.subtrack = i;
		t.area = i;
		t.alternate = i == 1;
		t.isrc = "ISRC" + std::to_string(i);
		Tags& g = t.tags;
		g.title = "Tïtle";
		g.title_sort = "ts";
		g.subtitle = "sub";
		g.artists = {"One", "Two"};
		g.artist = "One & Two";
		g.artist_sort = "as";
		g.album = "Album";
		g.album_sort = "als";
		g.album_artists = {"AA"};
		g.album_artist = "AA line";
		g.album_artist_sort = "aas";
		g.composers = {"C1", "C2"};
		g.genres = {"G"};
		g.conductors = {"K"};
		g.lyricists = {"L"};
		g.performers = {{"P", "violin"}, {"Q", ""}};
		g.work = "W";
		g.movement = "M";
		g.movement_number = 2;
		g.movement_total = 4;
		g.date = "2001-02-03";
		g.original_date = "1999";
		g.track = 7;
		g.track_total = 9;
		g.disc = 1;
		g.disc_total = 2;
		g.disc_subtitle = "ds";
		g.compilation = true;
		g.label = "lab";
		g.catalog_number = "cat";
		g.comment = "com";
		g.lyrics = std::string("line one\nline two\0with a zero byte", 33);
		g.mb_recording_id = "r";
		g.mb_track_id = "t";
		g.mb_album_id = "a";
		g.mb_release_group_id = "g";
		g.track_gain = {true, -6.5, 0.9};
		g.album_gain = {true, 1.25, 1.0};
		g.other = {{"MOOD", "calm"}, {"X", ""}};
		t.audio = {"FLAC", 123.456, 96000, 2, 24, 0, true};
		in.tracks.push_back(t);
	}
	const std::string bytes = pack(in);
	FileRecord out;
	ASSERT_TRUE(unpack(bytes, out));
	EXPECT_EQ(pack(out), bytes);
	EXPECT_EQ(out.size, in.size);
	EXPECT_EQ(out.mtime, -5);
	ASSERT_EQ(out.tracks.size(), 2u);
	EXPECT_EQ(out.tracks[1].tags.artists, (Names{"One", "Two"}));
	EXPECT_EQ(out.tracks[1].tags.performers[0].second, "violin");
	EXPECT_EQ(out.tracks[1].tags.lyrics, in.tracks[1].tags.lyrics);
	EXPECT_DOUBLE_EQ(out.tracks[0].tags.track_gain.db, -6.5);
	EXPECT_DOUBLE_EQ(out.tracks[0].audio.seconds, 123.456);
	EXPECT_TRUE(out.tracks[1].alternate);
	FileRecord problem;
	problem.problem = "what went wrong";
	ASSERT_TRUE(unpack(pack(problem), out));
	EXPECT_EQ(out.problem, "what went wrong");
	EXPECT_TRUE(out.tracks.empty());

	// Bytes that are not a record are refused, whatever they are: cut short, too long, changed.
	for (size_t n = 0; n < bytes.size(); n += n < 64 ? 1 : 37) EXPECT_FALSE(unpack(std::string_view(bytes).substr(0, n), out)) << n;
	EXPECT_FALSE(unpack(bytes + "x", out));
	EXPECT_FALSE(unpack("", out));
	EXPECT_FALSE(unpack("this is not a record at all", out));
	for (size_t at = 4; at < bytes.size(); at += 3) {
		std::string changed = bytes;
		changed[at] = (char)(changed[at] ^ 0xFF);
		unpack(changed, out);               // may or may not be a record; it must not crash or eat the memory
	}
}

// A helper's answer is taken apart without trusting a count in it (a file that took a helper
// over could send anything). Found by fuzzing: a number of loudness blocks near 2^62, which times
// four comes round to the length that is there, was asked for as a vector of that size.
TEST(Probe, ACountInAnAnswerIsNotBelieved) {
	LoudnessResult measured;
	measured.ok = true;
	measured.lufs = -14;
	measured.blocks = {0.5f};
	std::string bytes = pack(measured);
	LoudnessResult back;
	ASSERT_TRUE(unpack(bytes, back));
	ASSERT_EQ(back.blocks, measured.blocks);
	const size_t count_at = bytes.size() - sizeof(float) - 8;
	for (const uint64_t count : {0x4000000000000001ull, 0x8000000000000001ull, 0xC000000000000001ull, 2ull, 0ull}) {
		for (int i = 0; i < 8; ++i) bytes[count_at + (size_t)i] = (char)(count >> (8 * i));
		EXPECT_FALSE(unpack(bytes, back)) << std::hex << count;
		EXPECT_TRUE(back.blocks.empty());
	}
}

TEST(ProbePool, ReadsWithHelpers) {
	std::vector<std::string> paths;
	for (int i = 0; i < 25; ++i) paths.push_back(test_files::write_file("pool-" + std::to_string(i) + ".flac", song("Song " + std::to_string(i), "Artist", "Album", i + 1)));
	paths.push_back((test_files::temp_dir() / "pool-missing.flac").generic_string());
	ProbePool::Options options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 3;
	ProbePool pool(options);
	ASSERT_TRUE(pool.isolated());
	std::vector<FileRecord> got(paths.size());
	std::vector<int> times(paths.size(), 0);
	EXPECT_TRUE(pool.run(paths, [&](size_t i, FileRecord&& r) {
		got[i] = std::move(r);
		++times[i];
	}));
	for (size_t i = 0; i < 25; ++i) {
		ASSERT_EQ(times[i], 1) << i;
		ASSERT_EQ(got[i].tracks.size(), 1u) << i;
		EXPECT_EQ(got[i].tracks[0].tags.title, "Song " + std::to_string(i));
	}
	EXPECT_EQ(times[25], 1);
	EXPECT_FALSE(got[25].problem.empty());
	// The pool can be used again, and for nothing.
	int count = 0;
	EXPECT_TRUE(pool.run({paths[3]}, [&](size_t, FileRecord&& r) { count += (int)r.tracks.size(); }));
	EXPECT_EQ(count, 1);
	EXPECT_TRUE(pool.run({}, [&](size_t, FileRecord&&) { ++count; }));
	EXPECT_EQ(count, 1);
}

// A helper that writes without being asked (a fault, or one taken over by a file it read) is held
// back by what it writes into, and what waits to be taken here stays small. Until 2026-12-11 the
// Windows reader thread took everything into memory, as fast as the pipe ran (the readers' second
// pass of the audit of 2026-12-11; on Linux the socket's buffer always held it back).
TEST(HelperProcess, AHelperThatWritesUnaskedIsHeldBack) {
	HelperProcess helper;
	ASSERT_TRUE(helper.start(ARIETTA_FAKE_PROBE_PATH));
	const std::string question = "flood";
	const unsigned char head[4] = {(unsigned char)question.size(), 0, 0, 0};
	ASSERT_TRUE(helper.send(head, 4));
	ASSERT_TRUE(helper.send(question.data(), question.size()));
	const auto began = std::chrono::steady_clock::now();
	while (helper.waiting() == 0 && std::chrono::steady_clock::now() - began < std::chrono::seconds(10))
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_GT(helper.waiting(), 0u);
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	EXPECT_LT(helper.waiting(), (size_t)2 << 20);
	// Some of it is taken, and the helper writes on into the room that leaves.
	char buffer[1 << 16];
	size_t taken = 0;
	for (int i = 0; i < 64; ++i) {
		const long got = helper.take(buffer, sizeof buffer);
		if (got > 0) taken += (size_t)got;
	}
	EXPECT_GT(taken, 0u);
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	EXPECT_LT(helper.waiting(), (size_t)2 << 20);
	const auto stopping = std::chrono::steady_clock::now();
	helper.stop(true);
	EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(5));
}

// A helper at rest that does not end when its input does (stuck, or taken over) is ended after two
// seconds. Until 2026-12-11 it was waited for without a limit, and with it whatever let go of its
// pool: a scan, a conversion, the app quitting (the readers' second pass of the audit).
TEST(HelperProcess, AHelperThatDoesNotEndWhenItsInputDoesIsEnded) {
	HelperProcess helper;
	ASSERT_TRUE(helper.start(ARIETTA_FAKE_PROBE_PATH));
	const std::string question = "will-hang";
	const unsigned char head[4] = {(unsigned char)question.size(), 0, 0, 0};
	ASSERT_TRUE(helper.send(head, 4));
	ASSERT_TRUE(helper.send(question.data(), question.size()));
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	std::atomic<bool> stopped = false;
	std::thread stopper([&] {
		helper.stop(false);
		stopped = true;
	});
	const auto began = std::chrono::steady_clock::now();
	while (!stopped && std::chrono::steady_clock::now() - began < std::chrono::seconds(6)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	EXPECT_TRUE(stopped.load()) << "stop() still waits after six seconds";
	if (!stopped) helper.stop(true);   // (so that the wait above ends after all)
	stopper.join();
	EXPECT_FALSE(helper.running());
}

// While the caller works on what it was given, the helpers read on: until 2026-12-23 they stood
// still (the scanner's writing was half of a first scan's time).
TEST(ProbePool, ReadsOnWhileTheCallerIsBusy) {
	const std::string good = test_files::write_file("busy-fine.flac", song("Fine", "A", "B", 1));
	const std::vector<std::string> paths = {good, test_files::write_file("busy-will-hang.flac", song("x", "A", "B", 2))};
	ProbePool::Options options;
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	options.workers = 1;
	options.seconds_per_file = 1;
	ProbePool pool(options);
	ASSERT_TRUE(pool.isolated());
	const auto caller = std::this_thread::get_id();
	const auto began = std::chrono::steady_clock::now();
	EXPECT_TRUE(pool.run(paths, [&](size_t i, FileRecord&&) {
		EXPECT_EQ(std::this_thread::get_id(), caller);
		if (i == 0) std::this_thread::sleep_for(std::chrono::seconds(1));
	}));
	// The second file is given up a second after it was asked about, which is while the first is worked on.
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(), 1.7);

	// What the caller throws comes out, a "no" ends it, and the pool goes on to work after both.
	const std::vector<std::string> many(600, good);
	EXPECT_THROW(pool.run(many, [](size_t, FileRecord&&) { throw std::runtime_error("full"); }), std::runtime_error);
	int got = 0;
	EXPECT_FALSE(pool.run(many, [&](size_t, FileRecord&&) { ++got; }, [&] { return got >= 5; }));
	EXPECT_EQ(got, 5);
	got = 0;
	EXPECT_TRUE(pool.run(many, [&](size_t, FileRecord&& r) { got += r.problem.empty(); }));
	EXPECT_EQ(got, 600);
}

TEST(ProbePool, SurvivesWhatAFileDoesToItsReader) {
	const std::string good = test_files::write_file("fine.flac", song("Fine", "A", "B", 1));
	const std::vector<std::string> paths = {good, test_files::write_file("will-crash.flac", song("x", "A", "B", 2)), good,
	                                        test_files::write_file("will-hang.flac", song("x", "A", "B", 3)), good,
	                                        test_files::write_file("is-nonsense.flac", song("x", "A", "B", 4)), good, good};
	ProbePool::Options options;
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	options.workers = 2;
	options.seconds_per_file = 0.6;
	ProbePool pool(options);
	ASSERT_TRUE(pool.isolated());
	std::vector<FileRecord> got(paths.size());
	EXPECT_TRUE(pool.run(paths, [&](size_t i, FileRecord&& r) { got[i] = std::move(r); }));
	EXPECT_EQ(got[1].problem, "reading this file made the reader crash");
	EXPECT_EQ(got[3].problem, "reading this file took too long");
	EXPECT_EQ(got[5].problem, "the reader's answer for this file makes no sense");
	for (const size_t i : {0u, 2u, 4u, 6u, 7u}) {
		EXPECT_EQ(got[i].problem, "") << i;
		ASSERT_EQ(got[i].tracks.size(), 1u) << i;
		EXPECT_EQ(got[i].tracks[0].tags.title, "Fine");
	}

	// No helper program: the files are read all the same, in this process, and the pool says so.
	options.helper = (test_files::temp_dir() / "no-such-helper").generic_string();
	ProbePool bare(options);
	EXPECT_FALSE(bare.isolated());
	int read = 0;
	EXPECT_TRUE(bare.run({good, good}, [&](size_t, FileRecord&& r) { read += (int)r.tracks.size(); }));
	EXPECT_EQ(read, 2);
	// A program that is something else entirely.
	options.helper = "/bin/true";
	ProbePool wrong(options);
	EXPECT_FALSE(wrong.isolated());

	// Stopping in the middle.
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	ProbePool stopped(options);
	int seen = 0;
	EXPECT_FALSE(stopped.run(std::vector<std::string>(200, good), [&](size_t, FileRecord&&) { ++seen; }, [&] { return seen >= 5; }));
	EXPECT_GE(seen, 5);
	EXPECT_LT(seen, 200);
}

// A kind of file the tag reader does not know is described by the decoder: named after what
// it is, known to be lossless, and its title is left to be read from the file's name.
TEST(Scanner, AFileOnlyTheDecoderKnows) {
	Bytes samples(8000 * 3 * 2);
	for (size_t i = 0; i < samples.size(); ++i) samples[i] = (uint8_t)(i * 7);
	const fs::path dir = test_files::temp_dir() / "decoder-only" / "Some Band - Wide Files (2020)";
	fs::create_directories(dir);
	const fs::path file = dir / "03 - Third Piece.w64";
	const Bytes bytes = test_files::wave64(2, 8000, 24, samples);
	std::FILE* f = std::fopen(file.generic_string().c_str(), "wb");
	ASSERT_TRUE(f);
	std::fwrite(bytes.data(), 1, bytes.size(), f);
	std::fclose(f);
	const FileRecord record = probe_file(file.generic_string());
	ASSERT_TRUE(record.problem.empty()) << record.problem;
	ASSERT_EQ(record.tracks.size(), 1u);
	EXPECT_EQ(record.tracks[0].audio.format, "Wave64");
	EXPECT_TRUE(record.tracks[0].audio.lossless);
	EXPECT_EQ(record.tracks[0].audio.bits, 24);
	EXPECT_EQ(record.tracks[0].audio.rate, 8000);
	EXPECT_NEAR(record.tracks[0].audio.seconds, 1.0, 0.01);
	EXPECT_EQ(record.tracks[0].tags.title, "");
	// In the library: title, number, artist and album from the names, as for any file without tags.
	Library library((test_files::temp_dir() / "decoder-only.db").generic_string());
	library.add_root((test_files::temp_dir() / "decoder-only").generic_string());
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	scan(library, options);
	const std::vector<AlbumRow> albums = library.albums();
	ASSERT_EQ(albums.size(), 1u);
	EXPECT_EQ(albums[0].title, "Wide Files");
	const std::vector<TrackRow> tracks = library.album_tracks(albums[0].id);
	ASSERT_EQ(tracks.size(), 1u);
	EXPECT_EQ(tracks[0].title, "Third Piece");
	EXPECT_EQ(tracks[0].track, 3);
	EXPECT_EQ(tracks[0].format, "Wave64");
	EXPECT_TRUE(tracks[0].lossless);
}

TEST(Scanner, FirstScanAndNothingToDoAfterwards) {
	Tree tree("scan-first");
	tree.fill();
	tree.put("notes.txt", {'h', 'i'});
	tree.put("Blondie/Autoamerican/cover.jpg", {1, 2, 3});
	tree.put(".hidden/secret.flac", song("Secret", "Nobody", "Hidden", 1));
	tree.put("Blondie/.unwanted/half.flac", song("Half", "Nobody", "Hidden", 2));
	Bytes junk(2000);
	for (size_t i = 0; i < junk.size(); ++i) junk[i] = (uint8_t)(i * 31 + 7);
	tree.put("broken.flac", junk);
	std::vector<ScanProgress::Stage> stages;
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	size_t last_read = 0;
	options.progress = [&](const ScanProgress& p) {
		if (stages.empty() || stages.back() != p.stage) stages.push_back(p.stage);
		last_read = p.read;
	};
	ScanResult r = scan(tree.lib, options);
	EXPECT_TRUE(r.isolated);
	EXPECT_FALSE(r.cancelled);
	EXPECT_EQ(r.found, 6u);                                        // the hidden folders and the other files are not looked at
	EXPECT_EQ(r.added, 6u);
	EXPECT_EQ(r.changed + r.unchanged + r.moved + r.missing + r.back, 0u);
	ASSERT_EQ(r.unreadable.size(), 1u);
	EXPECT_EQ(r.unreadable[0].first, (tree.root / "broken.flac").generic_string());
	EXPECT_TRUE(r.skipped_roots.empty());
	EXPECT_EQ(stages, (std::vector<ScanProgress::Stage>{ScanProgress::Stage::Listing, ScanProgress::Stage::Reading, ScanProgress::Stage::Finishing}));
	EXPECT_EQ(last_read, 6u);
	EXPECT_EQ(tree.track_titles(), (Names{"Europa", "Live It Up", "Here's Looking at You", "Born Under Punches", "Crosseyed and Painless"}));
	EXPECT_EQ(tree.lib.summary().unreadable_files, 1);
	EXPECT_GT(tree.lib.roots()[0].last_scan, 0);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(tree.track_id("Europa"), t));
	EXPECT_EQ(t.path, (tree.root / "Blondie/Autoamerican/01 Europa.flac").generic_string());

	// Again: every file is known, none is read (not even the broken one).
	r = tree.scan();
	EXPECT_EQ(r.found, 6u);
	EXPECT_EQ(r.unchanged, 6u);
	EXPECT_EQ(r.added + r.changed + r.moved + r.missing + r.back, 0u);
	EXPECT_TRUE(r.unreadable.empty());
}

TEST(Scanner, ASharedNameOrFolderDoesNotProveAMove) {
	for (const std::string path : {"b/01.flac", "a/02.flac"}) {
		SCOPED_TRACE(path);
		Tree tree("scan-collision");
		const Bytes first = song("One", "Band", "Album", 1), other = song("Two", "Duo!", "Other", 2);
		ASSERT_EQ(first.size(), other.size());
		tree.put("a/01.flac", first);
		tree.scan();
		const int64_t old = tree.track_id("One");
		ASSERT_NE(old, 0);
		tree.lib.set_rating(old, 9);
		tree.lib.count_play(old);
		tree.lib.correct(old, "title", "Edited");
		tree.scan();
		const int64_t list = tree.lib.add_playlist("Keep");
		tree.lib.add_to_playlist(list, {PlaylistAddition{old, {}, {}, {}, {}, 0}});
		const auto when = fs::last_write_time(tree.root / "a/01.flac");
		fs::remove(tree.root / "a/01.flac");
		tree.put(path, other);
		fs::last_write_time(tree.root / path, when);
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 0u);
		EXPECT_EQ(r.added, 1u);
		EXPECT_EQ(r.missing, 1u);
		EXPECT_EQ(tree.scan().unchanged, 1u);
		TrackRow t;
		ASSERT_TRUE(tree.lib.track(old, t));
		EXPECT_FALSE(t.present);
		EXPECT_EQ(t.title, "Edited");
		EXPECT_EQ(t.rating, 9);
		EXPECT_EQ(t.play_count, 1);
		const auto entries = tree.lib.playlist_entries(list);
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_FALSE(entries.front().there);
		EXPECT_EQ(entries.front().track.id, old);
		EXPECT_EQ(tree.track_titles(), Names{"Two"});
		ASSERT_TRUE(tree.lib.track(tree.track_id("Two"), t));
		EXPECT_NE(t.id, old);
		EXPECT_EQ(t.rating, 0);
		EXPECT_EQ(t.play_count, 0);
	}
}

TEST(Scanner, ARecordingMustBeUniqueOnBothSidesOfAMove) {
	for (const int originals : {1, 2}) {
		SCOPED_TRACE(originals);
		Tree tree("scan-ambiguous");
		const Bytes track = song("One", "Band", "Album", 1);
		tree.put("old/01.flac", track);
		if (originals == 2) tree.put("old/02.flac", track);
		tree.scan();
		const int64_t old = tree.track_id("One");
		ASSERT_NE(old, 0);
		tree.lib.set_rating(old, 9);
		fs::remove_all(tree.root / "old");
		tree.put("new/01.flac", track);
		if (originals == 1) tree.put("new/02.flac", track);

		ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		options.workers = 1;
		options.step_seconds = 0;  // separate writes even for two quick probes
		const ScanResult r = scan(tree.lib, options);
		EXPECT_EQ(r.moved, 0u);
		EXPECT_EQ(r.added, 3 - originals);
		EXPECT_EQ(r.missing, originals);
		EXPECT_EQ(tree.scan().unchanged, 3 - originals);
		TrackRow row;
		ASSERT_TRUE(tree.lib.track(old, row));
		EXPECT_FALSE(row.present);
		EXPECT_EQ(row.rating, 9);
	}
}

TEST(Scanner, CancellationBeforeMatchingLeavesTheMoveForTheNextScan) {
	Tree tree("scan-pending");
	tree.put("old.flac", song("One", "Band", "Album", 1));
	tree.scan();
	const int64_t old = tree.track_id("One");
	ASSERT_NE(old, 0);
	// Tagged anew as it moved: its bytes are another file's, what it says of its music the same.
	fs::remove(tree.root / "old.flac");
	tree.put("new.flac", song("One", "Band", "Album", 1, "tagged anew"));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	bool stop = false;
	options.progress = [&](const ScanProgress& p) { if (p.read) stop = true; };
	options.cancelled = [&] { return stop; };
	const ScanResult r = scan(tree.lib, options);
	EXPECT_TRUE(r.cancelled);
	EXPECT_EQ(r.moved + r.missing + r.added, 0u);
	EXPECT_EQ(tree.scan().moved, 1u);
	EXPECT_EQ(tree.track_id("One"), old);
}

TEST(Scanner, AFileOfTheSameSizeAndTimeElsewhereIsNoMove) {
	Tree tree("scan-same-stat");
	const Bytes one = song("One", "Band", "Album", 1), two = song("Two", "Band", "Other", 1);
	ASSERT_EQ(one.size(), two.size());
	tree.put("a/one.flac", one);
	ScanResult r = tree.scan();
	ASSERT_EQ(r.added, 1u);
	const int64_t first = tree.track_id("One");
	tree.lib.set_rating(first, 9);
	tree.lib.count_play(first);
	const auto when = fs::last_write_time(tree.root / "a/one.flac");
	fs::remove(tree.root / "a/one.flac");
	tree.put("b/two.flac", two);
	fs::last_write_time(tree.root / "b/two.flac", when);
	r = tree.scan();
	EXPECT_EQ(r.moved, 0u);
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(tree.track_titles(), (Names{"Two"}));
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(tree.track_id("Two"), t));
	EXPECT_EQ(t.rating, 0);
	EXPECT_EQ(t.play_count, 0);
	// A file renamed in its folder is still a move.
	fs::rename(tree.root / "b/two.flac", tree.root / "b/02 two.flac");
	r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added, 0u);
	// So is one moved to another folder under its own name.
	fs::create_directories(tree.root / "c");
	fs::rename(tree.root / "b/02 two.flac", tree.root / "c/02 two.flac");
	r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added, 0u);
}

TEST(Scanner, ChangedMovedRenamedAndDeletedFiles) {
	Tree tree("scan-changes");
	tree.fill();
	tree.scan();
	const int64_t europa = tree.track_id("Europa"), live = tree.track_id("Live It Up"), born = tree.track_id("Born Under Punches");
	tree.lib.set_rating(europa, 9);
	tree.lib.set_rating(live, 8);
	tree.lib.set_rating(born, 7);
	tree.lib.count_play(live);

	// Tagged anew in place.
	tree.put("Blondie/Autoamerican/01 Europa.flac", song("Europa (Overture)", "Blondie", "Autoamerican", 1));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(r.unchanged, 4u);
	EXPECT_EQ(r.added + r.moved + r.missing, 0u);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(europa, t));
	EXPECT_EQ(t.title, "Europa (Overture)");
	EXPECT_EQ(t.rating, 9);

	// Renamed, and a whole album moved to another place.
	fs::rename(tree.root / "Blondie/Autoamerican/02 Live It Up.flac", tree.root / "Blondie/Autoamerican/02 - Live It Up!.flac");
	fs::create_directories(tree.root / "New Wave");
	fs::rename(tree.root / "Talking Heads", tree.root / "New Wave/Talking Heads (1980)");
	r = tree.scan();
	EXPECT_EQ(r.moved, 3u);
	EXPECT_EQ(r.added + r.changed + r.missing, 0u);
	EXPECT_EQ(r.unchanged, 2u);
	ASSERT_TRUE(tree.lib.track(live, t));
	EXPECT_EQ(t.path, (tree.root / "Blondie/Autoamerican/02 - Live It Up!.flac").generic_string());
	EXPECT_EQ(t.rating, 8);
	EXPECT_EQ(t.play_count, 1);
	ASSERT_TRUE(tree.lib.track(born, t));
	EXPECT_EQ(t.path, (tree.root / "New Wave/Talking Heads (1980)/Remain in Light/01.flac").generic_string());
	EXPECT_EQ(t.rating, 7);
	EXPECT_EQ(tree.lib.albums().size(), 2u);                       // still two albums, not three
	EXPECT_EQ(tree.lib.missing_files().size(), 0u);

	// Tagged anew and renamed in one go: found again by what it says about its music.
	fs::remove(tree.root / "Blondie/Autoamerican/02 - Live It Up!.flac");
	tree.put("Blondie/Autoamerican/2. Live It Up.flac", song("Live It Up", "Blondie", "Autoamerican", 2, "now with a comment"));
	r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added + r.missing, 0u);
	ASSERT_TRUE(tree.lib.track(live, t));
	EXPECT_EQ(t.path, (tree.root / "Blondie/Autoamerican/2. Live It Up.flac").generic_string());
	EXPECT_EQ(t.rating, 8);

	// Deleted: out of the lists, and known as missing.
	const Bytes kept = song("Here's Looking at You", "Blondie", "Autoamerican", 3);
	const fs::path third = tree.root / "Blondie/Autoamerican/03 Here's Looking at You.flac";
	const auto third_time = fs::last_write_time(third);
	fs::remove(third);
	r = tree.scan();
	EXPECT_EQ(r.missing, 1u);
	EXPECT_EQ(r.found, 4u);
	EXPECT_EQ(tree.track_titles().size(), 4u);
	EXPECT_EQ(tree.lib.summary().missing_files, 1);
	// A scan later it is not counted as missing a second time.
	r = tree.scan();
	EXPECT_EQ(r.missing, 0u);
	// Back as it was: there again.
	tree.put("Blondie/Autoamerican/03 Here's Looking at You.flac", kept);
	fs::last_write_time(third, third_time);
	r = tree.scan();
	EXPECT_EQ(r.back, 1u);
	EXPECT_EQ(r.added, 0u);
	EXPECT_EQ(tree.track_titles().size(), 5u);

	// A new file beside the others.
	tree.put("Blondie/Autoamerican/04 The Tide Is High.flac", song("The Tide Is High", "Blondie", "Autoamerican", 4));
	r = tree.scan();
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(r.unchanged, 5u);
	AlbumRow album;
	ASSERT_TRUE(tree.lib.album(tree.lib.search("autoamerican").albums.at(0).id, album));
	EXPECT_EQ(album.tracks, 4);
}

// A folder below a library folder that cannot be listed (its permissions changed, a disk linked
// in that is not mounted, an error of the disk) says nothing about the files in it: they are left
// as they were, and the folder is named. Until 2026-12-11 such a folder counted as empty, and its
// files were marked missing and forgotten after thirty days with their ratings.
TEST(Scanner, AFolderThatCannotBeListedKeepsItsFiles) {
#ifdef _WIN32
	GTEST_SKIP() << "Windows has no permission by which a folder's owner cannot list it";
#else
	if (::geteuid() == 0) GTEST_SKIP() << "the administrator lists every folder";
#endif
	Tree tree("scan-unlisted");
	tree.put("a/1.flac", song("One", "Band", "Album", 1));
	tree.put("b/2.flac", song("Two", "Band", "Album", 2));
	const fs::path elsewhere = test_files::temp_dir() / "scan-unlisted-elsewhere";
	fs::remove_all(elsewhere);
	fs::create_directories(elsewhere / "d");
	fs::copy_file(tree.root / "b/2.flac", elsewhere / "d/3.flac");
	{
		std::ofstream(elsewhere / "d/note.txt") << "x";
	}
	fs::create_directory_symlink(elsewhere / "d", tree.root / "linked");
	fs::create_directories(tree.root / "c");                       // as lost+found: nothing known in it
	ScanResult r = tree.scan();
	ASSERT_EQ(r.added, 3u);
	const int64_t two = tree.track_id("Two");
	ASSERT_NE(two, 0);
	tree.lib.set_rating(two, 8);
	struct Open {
		std::vector<fs::path> shut;
		~Open() {
			for (const fs::path& p : shut) fs::permissions(p, fs::perms::owner_all);
		}
	} open;
	fs::permissions(tree.root / "b", fs::perms::none);
	open.shut.push_back(tree.root / "b");
	fs::permissions(tree.root / "c", fs::perms::none);
	open.shut.push_back(tree.root / "c");
	fs::rename(elsewhere / "d", elsewhere / "d-away");             // the link leads nowhere now
	r = tree.scan();
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(tree.lib.summary().missing_files, 0);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(two, t));
	EXPECT_EQ(t.rating, 8);
	std::vector<std::string> named = r.unlisted;
	std::sort(named.begin(), named.end());
	const std::vector<std::string> expected = {(tree.root / "b").generic_string(), (tree.root / "linked").generic_string()};
	EXPECT_EQ(named, expected);                                    // not c: nothing known lies in it
	// Listed again, they are as before; a file that went meanwhile is missing then.
	for (const fs::path& p : open.shut) fs::permissions(p, fs::perms::owner_all);
	open.shut.clear();
	fs::rename(elsewhere / "d-away", elsewhere / "d");
	fs::remove(elsewhere / "d/3.flac");
	r = tree.scan();
	EXPECT_TRUE(r.unlisted.empty());
	EXPECT_EQ(r.missing, 1u);
	EXPECT_EQ(r.unchanged, 2u);
}

// A scan that was cancelled, or could not list a folder that holds known files, has not looked
// everywhere: it forgets nothing, also what has been missing for long.
TEST(Scanner, ACancelledScanForgetsNothing) {
	Tree tree("scan-cancelled-forgets-nothing");
	int64_t day = 0;
	tree.lib.set_clock([&] { return 1700000000 + day * 86400; });
	tree.put("Band/Album/1.flac", song("One", "Band", "Album", 1));
	tree.put("Band/Album/2.flac", song("Two", "Band", "Album", 2));
	tree.scan();
	fs::remove(tree.root / "Band/Album/2.flac");
	EXPECT_EQ(tree.scan().missing, 1u);
	day = 31;
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.cancelled = [] { return true; };
	EXPECT_TRUE(scan(tree.lib, options).cancelled);
	EXPECT_EQ(tree.lib.summary().missing_files, 1);
	tree.scan();                                                   // a whole scan forgets it
	EXPECT_EQ(tree.lib.summary().missing_files, 0);
}

// A drive that is not plugged in must not empty the library.
TEST(Scanner, AFolderThatIsAwayIsLeftAlone) {
	Tree tree("scan-away");
	tree.fill();
	tree.scan();
	const fs::path parked = test_files::temp_dir() / "scan-away-parked";
	fs::remove_all(parked);
	fs::rename(tree.root, parked);
	ScanResult r = tree.scan();
	ASSERT_EQ(r.skipped_roots.size(), 1u);
	EXPECT_EQ(r.skipped_roots[0].first, tree.root.generic_string());
	EXPECT_EQ(r.skipped_roots[0].second, "the folder cannot be reached");
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(tree.track_titles().size(), 5u);
	// The place where a drive is mounted is an empty folder while the drive is away.
	fs::create_directories(tree.root);
	r = tree.scan();
	ASSERT_EQ(r.skipped_roots.size(), 1u);
	EXPECT_NE(r.skipped_roots[0].second.find("empty now"), std::string::npos) << r.skipped_roots[0].second;
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(tree.track_titles().size(), 5u);
	EXPECT_EQ(tree.lib.summary().missing_files, 0);
	fs::remove(tree.root);
	fs::rename(parked, tree.root);
	r = tree.scan();
	EXPECT_TRUE(r.skipped_roots.empty());
	EXPECT_EQ(r.unchanged, 5u);

	// A library folder that never had files and has none: nothing to say.
	Tree empty("scan-empty");
	r = empty.scan();
	EXPECT_TRUE(r.skipped_roots.empty());
	EXPECT_EQ(r.found, 0u);
}

TEST(Scanner, FilesThatHarmTheirReaderAreNotedAndNotReadAgain) {
	Tree tree("scan-harm");
	tree.fill();
	tree.put("bad/this will crash.flac", song("x", "A", "B", 1));
	tree.put("bad/this will hang.flac", song("y", "A", "B", 2));
	ScanResult r = tree.scan(ARIETTA_FAKE_PROBE_PATH, 0.6);
	EXPECT_TRUE(r.isolated);
	EXPECT_EQ(r.found, 7u);
	EXPECT_EQ(r.added, 7u);
	ASSERT_EQ(r.unreadable.size(), 2u);
	Names why = {r.unreadable[0].second, r.unreadable[1].second};
	std::sort(why.begin(), why.end());
	EXPECT_EQ(why, (Names{"reading this file made the reader crash", "reading this file took too long"}));
	EXPECT_EQ(tree.track_titles().size(), 5u);                     // everything else is in the library
	r = tree.scan(ARIETTA_FAKE_PROBE_PATH, 0.6);
	EXPECT_EQ(r.unchanged, 7u);                                    // the two are known for what they are
	EXPECT_TRUE(r.unreadable.empty());
}

TEST(Scanner, StoppedInTheMiddle) {
	Tree tree("scan-stop");
	for (int i = 0; i < 40; ++i) tree.put("many/" + std::to_string(i) + ".flac", song("Song " + std::to_string(i), "Artist", "Album", i + 1));
	tree.scan();
	// Delete some and add some, then stop the scan while it reads.
	for (int i = 0; i < 5; ++i) fs::remove(tree.root / ("many/" + std::to_string(i) + ".flac"));
	for (int i = 40; i < 80; ++i) tree.put("many/" + std::to_string(i) + ".flac", song("Song " + std::to_string(i), "Artist", "Album", i + 1));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 1;
	size_t read = 0;
	options.progress = [&](const ScanProgress& p) { read = p.read; };
	options.cancelled = [&] { return read >= 10; };
	ScanResult r = scan(tree.lib, options);
	EXPECT_TRUE(r.cancelled);
	EXPECT_EQ(r.missing, 0u);                                      // a scan that did not finish says nothing about what is gone
	EXPECT_EQ(tree.lib.summary().missing_files, 0);
	EXPECT_GE(r.added, 10u);
	EXPECT_LT(r.added, 40u);
	// What was read is kept; the next scan does the rest.
	r = tree.scan();
	EXPECT_FALSE(r.cancelled);
	EXPECT_EQ(r.missing, 5u);
	EXPECT_EQ(tree.lib.summary().tracks, 75);
}

// A long scan hands over what it has while it goes on: whole albums, with their pictures.
TEST(Scanner, ALongScanShowsWhatItHasWhileItGoesOn) {
	Tree tree("scan-steps");
	for (int a = 0; a < 6; ++a) {
		const std::string album = "Album " + std::to_string(a);
		for (int i = 0; i < 4; ++i) tree.put("Band/" + album + "/" + std::to_string(i) + ".flac", song("Song " + std::to_string(i), "Band", album, i + 1));
		tree.put("Band/" + album + "/cover.jpg", {1, 2, 3});
	}
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 1;
	options.step_seconds = 0;                                      // after every file
	std::vector<size_t> albums_seen;
	bool pictures_there = true;
	options.step = [&] {
		const std::vector<AlbumRow> albums = tree.lib.albums();
		albums_seen.push_back(albums.size());
		for (const AlbumRow& a : albums) pictures_there = pictures_there && !a.cover.empty();
	};
	const ScanResult r = scan(tree.lib, options);
	EXPECT_EQ(r.added, 24u);
	ASSERT_EQ(albums_seen.size(), 24u);
	EXPECT_EQ(albums_seen.front(), 1u);
	EXPECT_EQ(albums_seen.back(), 6u);
	EXPECT_TRUE(std::is_sorted(albums_seen.begin(), albums_seen.end()));
	EXPECT_TRUE(pictures_there);
	EXPECT_EQ(tree.lib.summary().tracks, 24);
}

// A step in the middle of a scan must not forget a file that has been away for long: the scan may
// be about to find it under another name.
TEST(Scanner, AStepDoesNotForgetWhatTheScanMayYetFind) {
	Tree tree("scan-steps-keep");
	int64_t day = 0;
	tree.lib.set_clock([&] { return 1700000000 + day * 86400; });
	tree.put("Band/Album/09 Last.flac", song("Last", "Band", "Album", 9));
	tree.scan();
	const int64_t last = tree.track_id("Last");
	ASSERT_NE(last, 0);
	tree.lib.set_rating(last, 10);
	// Gone for forty days; the album gets other tracks meanwhile, so that the scan has files left.
	fs::remove(tree.root / "Band/Album/09 Last.flac");
	tree.put("Band/Album/01 First.flac", song("First", "Band", "Album", 1));
	tree.scan();
	EXPECT_EQ(tree.lib.summary().missing_files, 1);
	day = 40;
	// Back, tagged anew and under another name, and read after other new files.
	for (int i = 2; i < 6; ++i) tree.put("Band/Album/0" + std::to_string(i) + ".flac", song("Song " + std::to_string(i), "Band", "Album", i));
	tree.put("Band/Album/9. Last.flac", song("Last", "Band", "Album", 9, "tagged anew"));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 1;
	options.step_seconds = 0;
	int steps = 0;
	options.step = [&] { ++steps; };
	const ScanResult r = scan(tree.lib, options);
	EXPECT_EQ(steps, 5);
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added, 4u);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(last, t));
	EXPECT_EQ(t.rating, 10);
	EXPECT_EQ(t.path, (tree.root / "Band/Album/9. Last.flac").generic_string());
}

// An album's picture: an image beside the files by its name, the picture inside the files, or the
// one image that lies there.
TEST(Scanner, Covers) {
	using namespace test_files;
	Tree tree("scan-covers");
	const Bytes jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3}, png = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 9, 9}, inner = {0xFF, 0xD8, 0xFF, 0xE1, 7, 7};
	const auto with_picture = [&](const std::string& title, const std::string& album, int track) {
		return flac_with({{4, vorbis_comments({{"TITLE", title}, {"ARTIST", "Band"}, {"ALBUM", album}, {"ALBUMARTIST", "Band"}, {"TRACKNUMBER", std::to_string(track)}})},
		                  {6, flac_picture(4, "image/png", "back", png)}, {6, flac_picture(3, "image/jpeg", "", inner)}});
	};
	// Named images, of which "cover" is the one; a small copy and a back cover beside it.
	tree.put("Band/Named/01.flac", song("One", "Band", "Named", 1));
	tree.put("Band/Named/back.jpg", Bytes(500, 1));
	tree.put("Band/Named/Cover.JPG", jpeg);
	tree.put("Band/Named/AlbumArtSmall.jpg", Bytes(50, 2));
	// A picture inside the files, and an image beside them whose name says nothing: two images, so neither is "the one".
	tree.put("Band/Inside/01.flac", with_picture("In", "Inside", 1));
	tree.put("Band/Inside/photo1.jpg", Bytes(40, 3));
	tree.put("Band/Inside/photo2.jpg", Bytes(40, 3));
	// Only one image, whatever it is called.
	tree.put("Band/Lone/01.flac", song("Lo", "Band", "Lone", 1));
	tree.put("Band/Lone/IMG_0042.png", png);
	// A set of discs: the picture lies in the album's folder, above the folders of the discs.
	tree.put("Band/Set/CD1/01.flac", song("S1", "Band", "Set", 1));
	tree.put("Band/Set/CD2/01.flac", song("S2", "Band", "Set", 1));
	tree.put("Band/Set/folder.png", png);
	// Scans in a folder of their own.
	tree.put("Band/Scanned/01.flac", song("Sc", "Band", "Scanned", 1));
	tree.put("Band/Scanned/Scans/booklet-02.jpg", Bytes(30, 4));
	tree.put("Band/Scanned/Scans/front.jpg", jpeg);
	// Sets of scans as collectors name them: the outside of the booklet has the front on it; without
	// a booklet, the outside of the case.
	tree.put("Band/Pack/01.flac", song("Pa", "Band", "Pack", 1));
	for (const char* name : {"Cover In 1.jpg", "Cover Side.jpg", "Back Out.jpg", "Disc.jpg", "Booklet 02-03.jpg", "Cover Out.jpg"}) tree.put(std::string("Band/Pack/Artwork/") + name, Bytes(900, 5));
	tree.put("Band/Pack/Artwork/Booklet Out.jpg", Bytes(100, 5));
	tree.put("Band/Case/01.flac", song("Ca", "Band", "Case", 1));
	for (const char* name : {"Cover In 1.jpg", "Cover In 2.jpg", "Cover Side.jpg", "DVD.jpg"}) tree.put(std::string("Band/Case/Artwork/") + name, Bytes(900, 5));
	tree.put("Band/Case/Artwork/Cover Out.jpg", Bytes(100, 5));
	// Pages of a booklet and nothing that says "front": the first page.
	tree.put("Band/Pages/01.flac", song("Pg", "Band", "Pages", 1));
	for (const char* name : {"3_Book.JPG", "1_Book.JPG", "2_Book.JPG", "10_Book.JPG", "CD.jpg"}) tree.put(std::string("Band/Pages/") + name, Bytes(70, 6));
	// Nothing at all.
	tree.put("Band/Bare/01.flac", song("Ba", "Band", "Bare", 1));
	tree.scan();
	const auto album = [&](const std::string& title) {
		for (const AlbumRow& a : tree.lib.albums())
			if (a.title == title) return a;
		return AlbumRow{};
	};
	EXPECT_EQ(album("Named").cover, (tree.root / "Band/Named/Cover.JPG").generic_string());
	EXPECT_FALSE(album("Named").cover_embedded);
	EXPECT_EQ(album("Inside").cover, (tree.root / "Band/Inside/01.flac").generic_string());
	EXPECT_TRUE(album("Inside").cover_embedded);
	EXPECT_EQ(album("Lone").cover, (tree.root / "Band/Lone/IMG_0042.png").generic_string());
	EXPECT_EQ(album("Set").cover, (tree.root / "Band/Set/folder.png").generic_string());
	EXPECT_EQ(album("Scanned").cover, (tree.root / "Band/Scanned/Scans/front.jpg").generic_string());
	EXPECT_EQ(album("Pack").cover, (tree.root / "Band/Pack/Artwork/Booklet Out.jpg").generic_string());
	EXPECT_EQ(album("Case").cover, (tree.root / "Band/Case/Artwork/Cover Out.jpg").generic_string());
	EXPECT_EQ(album("Pages").cover, (tree.root / "Band/Pages/1_Book.JPG").generic_string());
	EXPECT_EQ(album("Bare").cover, "");

	Picture picture;
	ASSERT_TRUE(load_cover(album("Named"), picture));
	EXPECT_EQ(picture.data, jpeg);
	EXPECT_EQ(picture.mime, "image/jpeg");
	ASSERT_TRUE(load_cover(album("Inside"), picture));
	EXPECT_EQ(picture.data, inner);                                // the front cover, not the back that comes first in the file
	EXPECT_EQ(picture.mime, "image/jpeg");
	ASSERT_TRUE(load_cover(album("Lone"), picture));
	EXPECT_EQ(picture.mime, "image/png");
	EXPECT_FALSE(load_cover(album("Bare"), picture));

	// A picture put there later is found at the next scan, though no audio file changed; one taken
	// away is no longer the album's.
	tree.put("Band/Bare/front.jpg", jpeg);
	fs::remove(tree.root / "Band/Named/Cover.JPG");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.unchanged, r.found);
	EXPECT_EQ(album("Bare").cover, (tree.root / "Band/Bare/front.jpg").generic_string());
	EXPECT_EQ(album("Named").cover, (tree.root / "Band/Named/AlbumArtSmall.jpg").generic_string());   // the small copy is better than none; the back is no cover
	fs::remove(tree.root / "Band/Named/AlbumArtSmall.jpg");
	tree.scan();
	EXPECT_EQ(album("Named").cover, (tree.root / "Band/Named/back.jpg").generic_string());            // the one image that lies there
}

// An album kept as one file with a cue sheet beside it is its tracks, and follows the sheet.
TEST(Scanner, AlbumsInOneFileWithACueSheet) {
	Tree tree("scan-cue");
	std::mt19937 rng(5);
	Bytes pcm(6 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	tree.put("The Two - Hits (1972)/hits.flac", test_files::flac_verbatim(2, 44100, pcm));
	const auto sheet = [](const std::string& second) {
		const std::string text = "PERFORMER \"The Two\"\nTITLE \"Hits\"\nREM DATE 1972\nFILE \"hits.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\n"
		                         "TRACK 02 AUDIO\nTITLE \"" + second + "\"\nPERFORMER \"A Guest\"\nINDEX 01 00:02:00\nTRACK 03 AUDIO\nTITLE \"Three\"\nINDEX 01 00:04:37\n";
		return Bytes(text.begin(), text.end());
	};
	tree.put("The Two - Hits (1972)/hits.cue", sheet("Two"));
	tree.put("plain/song.flac", song("Plain", "Somebody", "Other", 1));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.found, 2u);                                        // the sheet is not a file of music
	const std::vector<AlbumRow> found = tree.lib.search("hits").albums;
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].artist, "The Two");
	EXPECT_EQ(found[0].year, 1972);
	EXPECT_EQ(found[0].tracks, 3);
	EXPECT_NEAR(found[0].seconds, 6.0, 0.01);
	std::vector<TrackRow> tracks = tree.lib.album_tracks(found[0].id);
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[1].title, "Two");
	EXPECT_EQ(tracks[1].artist, "A Guest");
	EXPECT_EQ(tracks[1].track, 2);
	EXPECT_NEAR(tracks[1].seconds, 2.0 + 37 / 75.0, 1e-6);
	const TrackRef second = tracks[1].ref();
	EXPECT_EQ(second.path, (tree.root / "The Two - Hits (1972)/hits.flac").generic_string());
	EXPECT_EQ(second.subtrack, 1);
	EXPECT_DOUBLE_EQ(second.from, 2.0);
	EXPECT_DOUBLE_EQ(second.to, 4.0 + 37 / 75.0);
	EXPECT_DOUBLE_EQ(tracks[2].ref().to, 0);
	// What the library hands out plays the right part of the file.
	const Bytes heard = test_files::read_all(*open_source(second));
	EXPECT_EQ(heard, Bytes(pcm.begin() + 2 * 44100 * 4, pcm.begin() + (4 * 44100 + 37 * 588) * 4));
	tree.lib.set_rating(tracks[1].id, 9);

	// The sheet is changed and nothing else: the tracks follow it, and stay the tracks they were.
	tree.put("The Two - Hits (1972)/hits.cue", sheet("Two (the long one)"));
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(r.unchanged, 1u);
	tracks = tree.lib.album_tracks(found[0].id);
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[1].title, "Two (the long one)");
	EXPECT_EQ(tracks[1].rating, 9);
	// The sheet is taken away: the file is one track again.
	fs::remove(tree.root / "The Two - Hits (1972)/hits.cue");
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	const std::vector<AlbumRow> now = tree.lib.search("hits").albums;
	ASSERT_EQ(now.size(), 1u);
	EXPECT_EQ(now[0].tracks, 1);
	EXPECT_DOUBLE_EQ(tree.lib.album_tracks(now[0].id).at(0).ref().from, 0);
}

// A game's list of songs beside its file (game_music.h) is to that file what a cue sheet is: when
// it comes, changes or goes, the file is read again; an ordinary playlist in the same folder
// changes nothing.
TEST(Scanner, AGamesListOfSongsBesideItsFile) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	Tree tree("scan-game-list");
	tree.put("Game/game.nsf", game_music_files::nsf({440, 660, 880}));
	tree.put("Game/song.flac", song("Plain", "Somebody", "Other", 1));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.found, 2u);
	const auto songs = [&] {
		std::vector<std::string> titles;
		for (const AlbumRow& a : tree.lib.search("Made Up Game").albums)
			for (const TrackRow& t : tree.lib.album_tracks(a.id)) titles.push_back(t.title);
		return titles;
	};
	EXPECT_EQ(songs().size(), 3u);
	const auto list = [&](const std::string& second) {
		const std::string text = "game.nsf::NSF,3,Third\ngame.nsf::NSF,1," + second + "\n";
		tree.put("Game/game.m3u", Bytes(text.begin(), text.end()));
	};
	list("First");
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(r.unchanged, 1u);
	EXPECT_EQ(songs(), (std::vector<std::string>{"Third", "First"}));
	list("The First");
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(songs(), (std::vector<std::string>{"Third", "The First"}));
	const std::string mix = "song.flac\n";
	tree.put("Game/mix.m3u", Bytes(mix.begin(), mix.end()));
	r = tree.scan();
	EXPECT_EQ(r.changed, 0u);
	fs::remove(tree.root / "Game/game.m3u");
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(songs().size(), 3u);
}

// Playlist files in the music folders are playlists of the library by themselves, kept as their
// files say; an album's list beside it, a game's list of songs (above) and a list of nothing
// Arietta plays are passed over.
// A playlist found in a music folder is a file anybody may have put there (an album downloaded
// with a list beside it), so the scan opens nothing it names: a file the library holds is the
// library's tracks of it, anything else is kept as the line names it. The scan used to read every
// file such a list named, wherever it lay, in the program's own process: a disc image outside the
// library was opened there by the SACD reader and made into its tracks.
TEST(Scanner, APlaylistFoundInTheFoldersOpensNothingItNames) {
	Tree tree("scan-found-opens-nothing");
	tree.fill();
	sacd_test::ImageSpec spec;
	for (unsigned i = 0; i < 16; ++i) spec.frames.push_back(Bytes(2 * 4704, (uint8_t)(0x55 + i)));
	spec.tracks = {{2, 4, "One"}, {7, 5, "Two"}, {13, 3, "Three"}};
	const sacd_test::Image outside = sacd_test::write_image("found-list-outside.iso", spec);
	{
		// The same disc inside the library.
		std::ifstream in(outside.path, std::ios::binary);
		tree.put("Discs/inside.iso", Bytes(std::istreambuf_iterator<char>(in), {}));
	}
	const std::string list = "#EXTM3U\n../Blondie/Autoamerican/01 Europa.flac\n" + outside.path + "\n../Discs/inside.iso\n";
	tree.put("Lists/Mixed.m3u", Bytes(list.begin(), list.end()));
	tree.scan();
	int64_t mixed = 0;
	for (const PlaylistRow& p : tree.lib.playlists())
		if (p.found) mixed = p.id;
	ASSERT_NE(mixed, 0);
	const std::vector<PlaylistEntry> entries = tree.lib.playlist_entries(mixed);
	ASSERT_EQ(entries.size(), 5u);
	EXPECT_TRUE(entries[0].in_library);
	EXPECT_EQ(entries[0].track.title, "Europa");
	// Outside the library: the line as it is, the image not opened (it would be its three tracks).
	EXPECT_FALSE(entries[1].in_library);
	EXPECT_EQ(entries[1].track.path, outside.path);
	EXPECT_EQ(entries[1].track.subtrack, -1);
	// Inside: the library's tracks of it.
	for (size_t i = 2; i < 5; ++i) {
		EXPECT_TRUE(entries[i].in_library) << i;
		EXPECT_EQ(entries[i].track.subtrack, (int)i - 2) << i;
	}
	EXPECT_EQ(entries[4].track.title, "Three");
}

// The scan never holds the library for writing while it waits for a helper, so what the window
// writes meanwhile (a rating, a play) goes in at once. The scan used to keep one transaction open
// for all its reading: a file that kept a helper busy kept the window's writes waiting, and after
// five seconds they were lost ("database is locked").
TEST(Scanner, TheLibraryIsNotHeldWhileAHelperIsWaitedFor) {
	const fs::path dir = test_files::temp_dir() / "scan-not-held";
	fs::remove_all(dir);
	fs::create_directories(dir / "music");
	const auto put = [&](const std::string& name, const Bytes& data) {
		std::ofstream out(dir / "music" / name, std::ios::binary);
		out.write((const char*)data.data(), (std::streamsize)data.size());
	};
	const std::string db = (dir / "library.db").generic_string();
	Library lib(db);
	lib.add_root((dir / "music").generic_string());
	put("1.flac", song("One", "A", "B", 1));
	put("2.flac", song("Two", "A", "B", 2));
	ScanOptions options;
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	options.workers = 1;
	options.seconds_per_file = 3;
	ASSERT_EQ(scan(lib, options).added, 2u);
	int64_t one = 0;
	for (const TrackRow& t : lib.search("One").tracks)
		if (t.title == "One") one = t.id;
	ASSERT_NE(one, 0);
	// A file that keeps its helper busy until the scan gives it up.
	put("will-hang.flac", song("x", "A", "B", 3));
	std::atomic<bool> reading{false};
	options.progress = [&](const ScanProgress& p) {
		if (p.stage == ScanProgress::Stage::Reading) reading = true;
	};
	std::thread scanning([&] { scan(lib, options); });
	while (!reading) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	Library window(db);
	const auto began = std::chrono::steady_clock::now();
	EXPECT_NO_THROW(window.set_rating(one, 8));
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
	scanning.join();
	EXPECT_LT(took, 1.0);
	TrackRow row;
	ASSERT_TRUE(lib.track(one, row));
	EXPECT_EQ(row.rating, 8);
}

TEST(Scanner, PlaylistsFoundInTheFolders) {
	Tree tree("scan-found-playlists");
	tree.fill();
	const auto put_text = [&](const std::string& inside, const std::string& text) { tree.put(inside, Bytes(text.begin(), text.end())); };
	// An album's list as rippers write it beside the album: every file of its folder.
	put_text("Blondie/Autoamerican/Blondie - Autoamerican.m3u", "01 Europa.flac\n02 Live It Up.flac\n03 Here's Looking at You.flac\n");
	put_text("Playlists/Evening.m3u8", "#EXTM3U\n../Talking Heads/Remain in Light/02.flac\n../Blondie/Autoamerican/01 Europa.flac\n../Gone/away.flac\n");
	put_text("Playlists/Two.xspf", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><title>Two of Them</title><trackList>\n"
	                               "<track><location>../Blondie/Autoamerican/03%20Here's%20Looking%20at%20You.flac</location></track>\n"
	                               "<track><location>../Talking%20Heads/Remain%20in%20Light/01.flac</location></track>\n</trackList></playlist>\n");
	// Part of an album, beside it: a playlist all the same.
	put_text("Talking Heads/Remain in Light/best.pls", "[playlist]\nFile1=02.flac\nNumberOfEntries=1\n");
	put_text("Playlists/Notes.m3u", "readme.txt\n");
	ScanResult r = tree.scan();
	EXPECT_EQ(r.added, 5u);
	const auto found = [&] {
		std::vector<PlaylistRow> out;
		for (PlaylistRow& p : tree.lib.playlists())
			if (p.found) out.push_back(std::move(p));
		return out;
	};
	const auto names = [&] {
		Names out;
		for (const PlaylistRow& p : found()) out.push_back(p.name);
		return out;
	};
	const auto titles = [&](int64_t playlist) {
		Names out;
		for (const PlaylistEntry& e : tree.lib.playlist_entries(playlist)) out.push_back(e.track.title + (e.in_library ? "" : " (not in the library)"));
		return out;
	};
	ASSERT_EQ(names(), (Names{"best", "Evening", "Two of Them"}));
	const int64_t evening = found()[1].id;
	EXPECT_EQ(found()[1].file, (tree.root / "Playlists/Evening.m3u8").generic_string());
	EXPECT_EQ(found()[1].entries, 3);
	EXPECT_EQ(titles(evening), (Names{"Crosseyed and Painless", "Europa", "away (not in the library)"}));
	EXPECT_EQ(titles(found()[2].id), (Names{"Here's Looking at You", "Born Under Punches"}));
	EXPECT_EQ(titles(found()[0].id), (Names{"Crosseyed and Painless"}));
	// Changed by changing its file only.
	tree.lib.add_to_playlist(evening, {PlaylistAddition{tree.track_id("Live It Up"), {}, {}, {}, {}, 0}});
	tree.lib.remove_from_playlist(evening, 0);
	tree.lib.move_in_playlist(evening, 0, 1);
	tree.lib.rename_playlist(evening, "Night");
	tree.lib.remove_playlist(evening);
	EXPECT_EQ(names(), (Names{"best", "Evening", "Two of Them"}));
	EXPECT_EQ(titles(evening), (Names{"Crosseyed and Painless", "Europa", "away (not in the library)"}));
	// Rules name it; the listener's own of the same name comes first, and keeps its name.
	std::vector<TrackRow> rows;
	ASSERT_TRUE(tree.lib.find_by_rule("in evening", rows));
	EXPECT_EQ(rows.size(), 2u);
	const int64_t own = tree.lib.add_playlist("Evening");
	PlaylistRow row;
	ASSERT_TRUE(tree.lib.playlist(own, row));
	EXPECT_EQ(row.name, "Evening");
	EXPECT_FALSE(row.found);
	EXPECT_EQ(tree.lib.find_playlist("evening"), own);
	ASSERT_TRUE(tree.lib.find_by_rule("in evening", rows));
	EXPECT_TRUE(rows.empty());
	EXPECT_EQ(tree.lib.playlists().front().id, own);         // the listener's own come first
	// A copy to change, as one's own.
	const int64_t copy = tree.lib.copy_playlist(evening, "");
	ASSERT_TRUE(tree.lib.playlist(copy, row));
	EXPECT_EQ(row.name, "Evening 2");
	EXPECT_FALSE(row.found);
	EXPECT_EQ(titles(copy), titles(evening));
	tree.lib.remove_from_playlist(copy, 2);
	EXPECT_EQ(titles(copy).size(), 2u);
	// The file changes: so does the playlist, under the same number.
	put_text("Playlists/Evening.m3u8", "#EXTM3U\n../Blondie/Autoamerican/02 Live It Up.flac\n");
	r = tree.scan();
	EXPECT_EQ(titles(evening), (Names{"Live It Up"}));
	// The album's list without one of its files: a playlist now.
	put_text("Blondie/Autoamerican/Blondie - Autoamerican.m3u", "01 Europa.flac\n02 Live It Up.flac\n");
	// Gone.
	fs::remove(tree.root / "Playlists/Two.xspf");
	r = tree.scan();
	EXPECT_EQ(names(), (Names{"best", "Blondie - Autoamerican", "Evening"}));
	// A library folder that cannot be reached leaves them as they were.
	const fs::path away = tree.root.generic_string() + "-away";
	fs::remove_all(away);
	fs::rename(tree.root, away);
	r = tree.scan();
	EXPECT_EQ(r.skipped_roots.size(), 1u);
	EXPECT_EQ(names(), (Names{"best", "Blondie - Autoamerican", "Evening"}));
	fs::rename(away, tree.root);
	// Taken out of the library with their folder.
	tree.lib.remove_root(tree.id);
	EXPECT_TRUE(found().empty());
	ASSERT_TRUE(tree.lib.playlist(copy, row));             // a copy is the listener's own
}

// The same with the sheet kept inside the file, as a tag.
TEST(Scanner, AlbumsInOneFileWithTheSheetInside) {
	Tree tree("scan-cue-inside");
	std::mt19937 rng(6);
	Bytes pcm(6 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string sheet = "REM COMMENT \"made by a ripping program\"\nPERFORMER \"The Inside Two\"\nTITLE \"Inner Hits\"\nREM DATE 1973\nFILE \"CDImage.wav\" WAVE\n"
	                          "TRACK 01 AUDIO\nTITLE \"Inner One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Inner Two\"\nINDEX 01 00:02:00\n"
	                          "TRACK 03 AUDIO\nTITLE \"Inner Three\"\nINDEX 01 00:04:37\n";
	const auto file = [&](const std::string& text) {
		return test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments({{"ALBUM", "Whole Album"}, {"CUESHEET", text}, {"MOOD", "inward"}}));
	};
	tree.put("inside/album.flac", file(sheet));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.added, 1u);
	std::vector<AlbumRow> found = tree.lib.search("inner hits").albums;
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].artist, "The Inside Two");
	EXPECT_EQ(found[0].year, 1973);
	std::vector<TrackRow> tracks = tree.lib.album_tracks(found[0].id);
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[1].title, "Inner Two");
	EXPECT_DOUBLE_EQ(tracks[1].ref().from, 2.0);
	EXPECT_NEAR(tracks[1].seconds, 2.0 + 37 / 75.0, 1e-6);
	EXPECT_EQ(test_files::read_all(*open_source(tracks[1].ref())), Bytes(pcm.begin() + 2 * 44100 * 4, pcm.begin() + (4 * 44100 + 37 * 588) * 4));
	// The sheet is not kept as a tag: its words are not what the tracks are found by. Other tags are.
	EXPECT_TRUE(tree.lib.search("ripping").tracks.empty());
	EXPECT_TRUE(tree.lib.search("cdimage").tracks.empty());
	tree.lib.set_rating(tracks[1].id, 7);

	// A sheet beside the file counts before the one inside; taken away again, the one inside counts.
	const std::string beside = "PERFORMER \"The Inside Two\"\nTITLE \"Inner Hits\"\nFILE \"album.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"Outer One\"\nINDEX 01 00:00:00\n"
	                           "TRACK 02 AUDIO\nTITLE \"Outer Two\"\nINDEX 01 00:03:00\n";
	tree.put("inside/album.cue", Bytes(beside.begin(), beside.end()));
	r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	found = tree.lib.search("inner hits").albums;
	ASSERT_EQ(found.size(), 1u);
	tracks = tree.lib.album_tracks(found[0].id);
	ASSERT_EQ(tracks.size(), 2u);
	EXPECT_EQ(tracks[1].title, "Outer Two");
	EXPECT_EQ(tracks[1].rating, 7);                               // the second track of the file is still the second track
	fs::remove(tree.root / "inside/album.cue");
	tree.scan();
	found = tree.lib.search("inner hits").albums;
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(tree.lib.album_tracks(found[0].id).size(), 3u);
	// A sheet inside that is none: the file is one track, with its own tags.
	tree.put("inside/album.flac", file("not a sheet at all"));
	tree.scan();
	found = tree.lib.search("whole album").albums;
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].tracks, 1);
}

// The library's music measured for loudness: each track, each album from its tracks together, by
// helper processes; only what is new or has changed is measured the next time.
TEST(Loudness, TheLibraryIsMeasured) {
	Tree tree("measure-library");
	// A second of a 1 kHz tone at a level, as a 16-bit WAV file named so that folder and file say what it is.
	const auto tone = [](double dbfs, double seconds = 4.0) {
		const double amplitude = std::pow(10.0, dbfs / 20.0);
		Bytes pcm((size_t)(seconds * 44100) * 4);
		for (size_t f = 0; f < pcm.size() / 4; ++f) {
			const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)f / 44100.0) * amplitude * 32767.0);
			std::memcpy(pcm.data() + f * 4, &v, 2);
			std::memcpy(pcm.data() + f * 4 + 2, &v, 2);
		}
		return test_files::wav(2, 44100, 16, pcm);
	};
	tree.put("Band - Loud and Quiet (2001)/01 - Loud.wav", tone(-20));
	tree.put("Band - Loud and Quiet (2001)/02 - Quiet.wav", tone(-30));
	tree.put("Band - Other (2002)/01 - Only.wav", tone(-14));
	tree.put("Loose.wav", tone(-26));
	tree.scan();
	EXPECT_EQ(tree.lib.loudness_count().tracks, 4);
	EXPECT_EQ(tree.lib.loudness_count().measured, 0);
	ASSERT_EQ(tree.lib.loudness_work().size(), 3u);                // two albums and a track by itself

	MeasureOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 2;
	std::vector<MeasureProgress> seen;
	options.progress = [&](const MeasureProgress& p) { seen.push_back(p); };
	MeasureResult r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 4u);
	EXPECT_EQ(r.albums, 3u);
	EXPECT_TRUE(r.problems.empty());
	EXPECT_TRUE(r.isolated);
	EXPECT_NEAR(r.music_seconds, 16.0, 0.01);
	ASSERT_FALSE(seen.empty());
	EXPECT_EQ(seen.front().tracks, 4u);
	EXPECT_EQ(seen.back().tracks_done, 4u);
	EXPECT_EQ(seen.back().albums_done, 3u);
	EXPECT_EQ(tree.lib.loudness_count().measured, 4);

	const auto row = [&](const std::string& title) {
		TrackRow t;
		EXPECT_TRUE(tree.lib.track(tree.track_id(title), t)) << title;
		return t;
	};
	const TrackRow loud = row("Loud"), quiet = row("Quiet"), only = row("Only"), loose = row("Loose");
	EXPECT_TRUE(loud.measured);
	// What to add to reach -18: the loud one is at -20, the quiet one at -30.
	EXPECT_NEAR(loud.loudness.track_gain_db, 2.0, 0.1);
	EXPECT_NEAR(quiet.loudness.track_gain_db, 12.0, 0.1);
	EXPECT_NEAR(loud.loudness.track_peak, 0.1, 0.002);
	EXPECT_NEAR(quiet.loudness.track_peak, 0.0316, 0.001);
	// The album: both tracks together (-22.6), the same number in both, and the higher of the peaks.
	EXPECT_NEAR(loud.loudness.album_gain_db, 4.6, 0.1);
	EXPECT_DOUBLE_EQ(loud.loudness.album_gain_db, quiet.loudness.album_gain_db);
	EXPECT_NEAR(quiet.loudness.album_peak, 0.1, 0.002);
	EXPECT_EQ(loud.loudness.album, quiet.loudness.album);
	EXPECT_NE(loud.loudness.album, only.loudness.album);
	EXPECT_NEAR(only.loudness.track_gain_db, -4.0, 0.1);
	EXPECT_NEAR(only.loudness.album_gain_db, -4.0, 0.1);
	EXPECT_NEAR(loose.loudness.track_gain_db, 8.0, 0.1);
	EXPECT_TRUE(loose.loudness.has_album);                         // by itself it is its own album

	// Nothing has changed: nothing to do.
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 0u);
	EXPECT_TRUE(tree.lib.loudness_work().empty());
	// An album gains a track: that album again, whole, and nothing else.
	tree.put("Band - Loud and Quiet (2001)/03 - Third.wav", tone(-20));
	tree.scan();
	ASSERT_EQ(tree.lib.loudness_work().size(), 1u);
	EXPECT_EQ(tree.lib.loudness_work()[0].tracks.size(), 3u);
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 3u);
	EXPECT_EQ(r.albums, 1u);
	EXPECT_NEAR(row("Loud").loudness.album_gain_db, 3.4, 0.15);    // two at -20 and one at -30: about -21.4
	// A file that is another length now (another master under the same name): measured anew, and
	// until then what was measured is not used for it.
	tree.put("Band - Other (2002)/01 - Only.wav", tone(-10, 5.0));
	tree.scan();
	EXPECT_FALSE(row("Only").measured);
	EXPECT_FALSE(row("Only").loudness.any());
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 1u);
	EXPECT_NEAR(row("Only").loudness.track_gain_db, -8.0, 0.1);
	// Tagged anew with the same audio (here: only the file's time changes): the measurement stays.
	fs::last_write_time(tree.root / "Loose.wav", fs::last_write_time(tree.root / "Loose.wav") + std::chrono::hours(1));
	EXPECT_EQ(tree.scan().changed, 1u);
	EXPECT_TRUE(row("Loose").measured);
	EXPECT_TRUE(tree.lib.loudness_work().empty());
	// Everything again, if asked.
	options.again = true;
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 5u);
	options.again = false;

	// A track that takes its helper down: noted, the rest of its album measured, and to be measured
	// still (Loudness.WhatCouldNotBeMeasuredIsMeasuredAgain).
	tree.put("Band - Trouble (2003)/01 - Fine.wav", tone(-18));
	tree.put("Band - Trouble (2003)/02 - The crash.wav", tone(-18));
	tree.scan();
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 1u);
	ASSERT_EQ(r.problems.size(), 1u);
	EXPECT_NE(r.problems[0].first.find("crash"), std::string::npos);
	EXPECT_NE(r.problems[0].second.find("crash"), std::string::npos);
	EXPECT_NEAR(row("Fine").loudness.track_gain_db, 0.0, 0.1);
	EXPECT_FALSE(row("The crash").loudness.has_track);            // its own loudness is not known ...
	EXPECT_NEAR(row("The crash").loudness.album_gain_db, 0.0, 0.1);            // ... its album's is, from the track that could be measured
	EXPECT_FALSE(row("The crash").measured);
	EXPECT_EQ(tree.lib.loudness_work().size(), 1u);
	options.passed_over = {r.failed.begin(), r.failed.end()};
	// Stopped at once: nothing is written, and the work is still there.
	tree.put("Band - Later (2004)/01 - Later.wav", tone(-18));
	tree.scan();
	options.helper = ARIETTA_PROBE_PATH;
	options.cancelled = [] { return true; };
	r = measure_library(tree.lib, options);
	EXPECT_TRUE(r.cancelled);
	EXPECT_EQ(tree.lib.loudness_work().size(), 2u);
}

// A file whose tags state its loudness: that is what the library hands on, until Arietta has measured it.
TEST(Loudness, TheTagsCountUntilItIsMeasured) {
	Tree tree("measure-tags");
	std::mt19937 rng(11);
	Bytes noise(2 * 44100 * 4);                                    // two seconds of noise: something to measure
	for (auto& b : noise) b = (uint8_t)rng();
	const test_files::Fields tags = {{"TITLE", "Stated"}, {"ARTIST", "Somebody"}, {"ALBUM", "Tagged"}, {"REPLAYGAIN_TRACK_GAIN", "-7.50 dB"},
	                                 {"REPLAYGAIN_TRACK_PEAK", "0.95"}, {"REPLAYGAIN_ALBUM_GAIN", "-6.00 dB"}, {"REPLAYGAIN_ALBUM_PEAK", "0.98"}};
	tree.put("Tagged/01.flac", test_files::flac_with_block(test_files::flac_verbatim(2, 44100, noise), 4, test_files::vorbis_comments(tags)));
	// A file too short to have a loudness (less than a block of 0.4 s): its tags stay what counts.
	test_files::Fields brief = tags;
	brief[0].second = "Brief";
	brief[2].second = "Short Things";
	tree.put("Short/01.flac", test_files::flac_tagged(brief));
	tree.scan();
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(tree.track_id("Stated"), t));
	EXPECT_FALSE(t.measured);
	EXPECT_DOUBLE_EQ(t.loudness.track_gain_db, -7.5);
	EXPECT_DOUBLE_EQ(t.loudness.track_peak, 0.95);
	EXPECT_DOUBLE_EQ(t.loudness.album_gain_db, -6.0);
	EXPECT_DOUBLE_EQ(t.loudness.album_peak, 0.98);
	EXPECT_EQ(tree.lib.loudness_count().from_tags, 2);
	MeasureOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	const MeasureResult r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 2u);
	ASSERT_TRUE(tree.lib.track(tree.track_id("Stated"), t));
	EXPECT_TRUE(t.measured);
	EXPECT_LT(t.loudness.track_gain_db, -12.0);                   // what was measured (full-scale noise is very loud), not what the tag claims
	EXPECT_GT(t.loudness.track_peak, 0.99);
	ASSERT_TRUE(tree.lib.track(tree.track_id("Brief"), t));
	EXPECT_FALSE(t.measured);
	EXPECT_DOUBLE_EQ(t.loudness.track_gain_db, -7.5);
	EXPECT_DOUBLE_EQ(t.loudness.album_gain_db, -6.0);
	EXPECT_TRUE(tree.lib.loudness_work().empty());                // and it is not measured again and again
}

// A track that could not be measured (its helper died or took too long, the share it is on was
// away) is not measured silence: it was stored as -200 LUFS with a length that fits, counted as
// measured, and never measured again. Its album stays to be measured; whoever measures again and
// again (the app, after every scan) can leave what failed for now, and say why once.
TEST(Loudness, WhatCouldNotBeMeasuredIsMeasuredAgain) {
	Tree tree("measure-failed");
	std::mt19937 rng(12);
	Bytes noise(2 * 44100 * 4);
	for (auto& b : noise) b = (uint8_t)rng();
	for (const auto& [file, title, track] : {std::tuple{"Two/01.flac", "Fine", "1"}, {"Two/02 crash.flac", "Breaks", "2"}})
		tree.put(file, test_files::flac_with_block(test_files::flac_verbatim(2, 44100, noise), 4,
		                                           test_files::vorbis_comments({{"TITLE", title}, {"ARTIST", "Band"}, {"ALBUM", "Two"}, {"TRACKNUMBER", track}})));
	tree.scan();
	MeasureOptions options;
	options.helper = ARIETTA_FAKE_PROBE_PATH;          // which dies on a file with "crash" in its name
	MeasureResult r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 1u);
	ASSERT_EQ(r.problems.size(), 1u);
	ASSERT_EQ(r.failed.size(), 1u);
	EXPECT_EQ(r.failed[0], tree.track_id("Breaks"));
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(tree.track_id("Breaks"), t));
	EXPECT_FALSE(t.measured);
	ASSERT_TRUE(tree.lib.track(tree.track_id("Fine"), t));
	EXPECT_TRUE(t.measured);
	EXPECT_EQ(tree.lib.loudness_count().measured, 1);
	ASSERT_EQ(tree.lib.loudness_work().size(), 1u) << "the album is to be measured again";
	// Left for now where asked: nothing is measured, and nothing said again.
	options.passed_over = {r.failed.begin(), r.failed.end()};
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks + r.albums + r.problems.size(), 0u);
	// With a helper that reads it, all of it.
	options.helper = ARIETTA_PROBE_PATH;
	options.passed_over.clear();
	r = measure_library(tree.lib, options);
	EXPECT_EQ(r.tracks, 2u);
	EXPECT_EQ(tree.lib.loudness_count().measured, 2);
	EXPECT_TRUE(tree.lib.loudness_work().empty());
}

// What the meter of before 2026-12-11 measured (its true peaks read low) is measured again by
// itself, once: a library of before has its albums to be measured, their numbers in use meanwhile,
// counted as not measured by today's meter, and not written into the files until measured anew.
TEST(Loudness, WhatTheOldMeterMeasuredIsMeasuredAgain) {
	const fs::path dir = test_files::temp_dir() / "measure-old-meter";
	fs::remove_all(dir);
	const fs::path music = dir / "music";
	const std::string db = (dir / "library.db").generic_string();
	std::mt19937 rng(13);
	Bytes noise(2 * 44100 * 4);
	for (auto& b : noise) b = (uint8_t)(rng() % 64);
	for (const auto& [file, title, track] : {std::tuple{"01.flac", "One", "1"}, {"02.flac", "Two", "2"}}) {
		fs::create_directories(music / "Band - Album");
		const Bytes data = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, noise), 4,
		                                               test_files::vorbis_comments({{"TITLE", title}, {"ARTIST", "Band"}, {"ALBUM", "Album"}, {"TRACKNUMBER", track}}));
		std::ofstream(music / "Band - Album" / file, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
	}
	MeasureOptions measure;
	measure.helper = ARIETTA_PROBE_PATH;
	measure.workers = 2;
	double gain = 0;
	{
		Library lib(db);
		lib.add_root(music.generic_string());
		ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		scan(lib, options);
		ASSERT_EQ(measure_library(lib, measure).tracks, 2u);
		ASSERT_TRUE(lib.loudness_work().empty());
		ASSERT_EQ(lib.loudness_tags_work().size(), 2u);
		TrackRow t;
		ASSERT_TRUE(lib.track(lib.tracks_of_albums().front().id, t));
		gain = t.loudness.track_gain_db;
	}
	{
		Db old(db);
		old.exec("DROP TABLE notes; DROP TABLE editions; DROP TABLE folder_documents; DROP INDEX tracks_release_group; ALTER TABLE files DROP COLUMN signature; ALTER TABLE tracks DROP COLUMN measured_by; PRAGMA user_version = 16");
	}
	Library lib(db);
	ASSERT_EQ(lib.loudness_work().size(), 1u) << "the album is to be measured again";
	EXPECT_EQ(lib.loudness_count().measured, 0);
	EXPECT_TRUE(lib.loudness_tags_work().empty()) << "the old meter's peaks are not written into the files";
	TrackRow t;
	ASSERT_TRUE(lib.track(lib.tracks_of_albums().front().id, t));
	EXPECT_TRUE(t.loudness.has_track) << "its numbers are used meanwhile";
	EXPECT_DOUBLE_EQ(t.loudness.track_gain_db, gain);
	EXPECT_EQ(measure_library(lib, measure).tracks, 2u);
	EXPECT_TRUE(lib.loudness_work().empty());
	EXPECT_EQ(lib.loudness_count().measured, 2);
	EXPECT_EQ(lib.loudness_tags_work().size(), 2u);
}

// What was measured goes into the files' own tags only when asked (Library::loudness_tags_work,
// names_job with Written::Loudness): ReplayGain's tags against -18 LUFS whatever the target, the
// album's numbers for each of its tracks, nothing for what is not measured or is DSD, and the
// file read again says it, so there is nothing more to do; a file measured anew is due again.
// Names every file system takes, also a phone's card and a stick in a car.
TEST(Convert, NamesEveryFileSystemTakes) {
	EXPECT_EQ(safe_file_name("AC/DC"), "AC_DC");
	EXPECT_EQ(safe_file_name("What? Now: \"Live\""), "What_ Now- 'Live'");
	EXPECT_EQ(safe_file_name("  Two  spaces\tand a tab.  "), "Two spaces and a tab");
	EXPECT_EQ(safe_file_name("..."), "_");
	EXPECT_EQ(safe_file_name(""), "_");
	EXPECT_EQ(safe_file_name("con"), "_con");
	EXPECT_EQ(safe_file_name("COM1.flac"), "_COM1.flac");
	EXPECT_EQ(safe_file_name("Console"), "Console");
	EXPECT_EQ(safe_file_name("...And You Will Know Us"), "And You Will Know Us") << "no hidden files";
	EXPECT_EQ(safe_file_name(". .x"), "x");
	// Cut at a letter's beginning, never inside one.
	EXPECT_EQ(safe_file_name("ab\xC3\xA9\xC3\xA9", 4), "ab\xC3\xA9");
	EXPECT_EQ(safe_file_name("ab\xC3\xA9\xC3\xA9", 5), "ab\xC3\xA9");
}

// What becomes of music of each kind, before anything is converted.
TEST(Convert, WhatBecomesOfTheMusic) {
	AudioFormat cd;
	cd.rate = 44100, cd.channels = 2, cd.pcm = PcmFormat::S16, cd.bits = 16;
	AudioFormat hires = cd;
	hires.rate = 96000, hires.channels = 6, hires.pcm = PcmFormat::S32, hires.bits = 24;
	AudioFormat dsd = cd;
	dsd.kind = SampleKind::DSD, dsd.rate = 2822400, dsd.bits = 1;
	const auto label = [](const AudioFormat& music, const ConvertOptions& o) { return converted_label(converted_format(music, o), o); };
	ConvertOptions flac;
	EXPECT_EQ(label(cd, flac), "FLAC 16/44.1");
	EXPECT_EQ(label(hires, flac), "FLAC 24/96");
	EXPECT_EQ(converted_format(hires, flac).channels, 6u);
	EXPECT_EQ(label(dsd, flac), "FLAC 24/88.2");
	flac.highest_rate = 48000;
	flac.bits = 16;
	EXPECT_EQ(label(hires, flac), "FLAC 16/48");
	EXPECT_EQ(label(dsd, flac), "FLAC 16/44.1") << "DSD made into PCM at a lower rate straight away";
	flac.stereo = true;
	EXPECT_EQ(converted_format(hires, flac).channels, 2u);
	ConvertOptions opus;
	opus.as = EncodeAs::Opus;
	if (can_encode(EncodeAs::Opus)) EXPECT_EQ(converted_format(cd, opus).rate, 48000u) << "Opus takes 48 kHz (as its encoder says)";
	EXPECT_EQ(converted_format(hires, opus).channels, 2u);
	EXPECT_EQ(label(cd, opus), "Opus 160k");
	ConvertOptions mp3;
	mp3.as = EncodeAs::Mp3;
	EXPECT_EQ(converted_format(hires, mp3).rate, 48000u);
	EXPECT_EQ(converted_format(dsd, mp3).rate, 44100u);
	EXPECT_EQ(label(cd, mp3), "MP3 VBR");
	mp3.kbps = 320;
	EXPECT_EQ(label(cd, mp3), "MP3 320k");
}

// Albums and a playlist written as Opus and as FLAC: every track a file of its own in a folder of
// its album, with the names the library has and the album's picture, the lossless copy sample for
// sample, the loudness measured where it holds, a playlist beside them; again, only what is new.
TEST(Convert, AlbumsAndAPlaylistInAnotherKindOfFile) {
	if (!can_encode(EncodeAs::Opus) || !can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make Opus or FLAC";
	Tree tree("convert");
	const auto noise = [](unsigned channels, size_t frames, unsigned bytes) {
		Bytes b(frames * channels * bytes);
		uint32_t x = 99;
		for (size_t i = 0; i < b.size(); ++i) b[i] = (uint8_t)((x = x * 1664525u + 1013904223u) >> 26);   // quiet: the low bits only
		return b;
	};
	const Bytes picture = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 1, 2, 3, 4};
	const Bytes cd = noise(2, 44100 + 123, 2);
	// The picture as the last block, the comments before it (flac_with_block marks what it adds as last).
	Bytes flac = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, cd), 6, test_files::flac_picture(3, "image/png", "", picture));
	const Bytes comments = test_files::vorbis_comments({{"TITLE", "First?"},
	                                                                      {"ARTIST", "Ann"},
	                                                                      {"ARTIST", "Bob"},
	                                                                      {"ALBUM", "Our Album"},
	                                                                      {"ALBUMARTIST", "Ann"},
	                                                                      {"TRACKNUMBER", "3/12"},
	                                                                      {"COMPOSER", "Cy"},
	                                                                      {"LABEL", "Small Label"},
	                                                                      {"ENCODER", "an old one"},
	                                                                      {"REPLAYGAIN_TRACK_GAIN", "+9.99 dB"}});
	Bytes head = {4, (uint8_t)(comments.size() >> 16), (uint8_t)(comments.size() >> 8), (uint8_t)comments.size()};
	head.insert(head.end(), comments.begin(), comments.end());
	flac.insert(flac.begin() + 42, head.begin(), head.end());
	tree.put("Ann - Our Album/03 First.flac", flac);
	const Bytes six = noise(6, 48000 / 2, 3);
	tree.put("Ann - Our Album/04 Wide.wav", test_files::wav(6, 48000, 24, six));
	tree.put("Ann - Our Album/05 Dsd.dsf", test_files::dsf_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"Dsd"}), test_files::id3_text("TRCK", {"5"})}, 3), 40));
	tree.scan();
	MeasureOptions measure;
	measure.helper = ARIETTA_PROBE_PATH;
	measure.workers = 2;
	measure_library(tree.lib, measure);
	tree.lib.correct(tree.track_id("Wide"), "title", "Wide, as Corrected");

	tree.scan();
	const std::vector<int64_t> ids = {tree.track_id("First?"), tree.track_id("Wide, as Corrected"), tree.track_id("Dsd")};
	for (const int64_t id : ids) ASSERT_NE(id, 0);
	const fs::path out = test_files::temp_dir() / "convert-out";
	fs::remove_all(out);

	ConvertJob job;
	job.tracks = ids;
	job.folder = (out / "opus").generic_string();
	job.options.as = EncodeAs::Opus;
	job.playlist = "For the Car";
	job.helper = ARIETTA_PROBE_PATH;
	job.workers = 2;
	size_t reports = 0;
	ConvertReport r = convert_tracks(tree.lib, job, [&](const ConvertProgress& p) {
		++reports;
		EXPECT_EQ(p.total, 3u);
	});
	for (const auto& [track, problem] : r.problems) ADD_FAILURE() << track << ": " << problem;
	EXPECT_EQ(r.made, 3u);
	EXPECT_EQ(r.kept, 0u);
	EXPECT_GE(reports, 4u);
	const fs::path album = out / "opus/Ann/Our Album";
	const fs::path first = album / "03 First_.opus", wide = album / "04 Wide, as Corrected.opus", dsd = album / "05 Dsd.opus";
	for (const fs::path& p : {first, wide, dsd}) ASSERT_TRUE(fs::exists(p)) << p;
	EXPECT_EQ(std::distance(fs::directory_iterator(album), fs::directory_iterator()), 3) << "nothing else beside them";

	Tags t;
	std::vector<Picture> pictures;
	ASSERT_TRUE(read_tags(first.generic_string(), t, nullptr, &pictures));
	EXPECT_EQ(t.title, "First?");
	EXPECT_EQ(t.artists, (std::vector<std::string>{"Ann", "Bob"}));
	EXPECT_EQ(t.track, 3);
	EXPECT_EQ(t.track_total, 12) << "the file's own form of the number stays";
	EXPECT_EQ(t.composers, (std::vector<std::string>{"Cy"}));
	EXPECT_EQ(t.label, "Small Label");
	int signed_ = 0;
	for (const auto& [key, value] : t.other)
		if (key == "ENCODER") {
			EXPECT_EQ(value, "Arietta " + arietta_release()) << "what the old file was encoded with is not said of the new one";
			++signed_;
		}
	EXPECT_EQ(signed_, 1) << "the new file says that Arietta wrote it";
	ASSERT_EQ(pictures.size(), 1u);
	EXPECT_TRUE(pictures[0].data == std::vector<uint8_t>(picture.begin(), picture.end()));
	TrackRow measured;
	ASSERT_TRUE(tree.lib.track(ids[0], measured));
	ASSERT_TRUE(measured.measured);
	EXPECT_TRUE(t.track_gain.known);
	EXPECT_NEAR(t.track_gain.db, measured.loudness.track_gain_db, 1.0 / 256) << "the measured loudness as Opus says it, not the old tag";

	ASSERT_TRUE(read_tags(wide.generic_string(), t, nullptr, &pictures));
	EXPECT_EQ(t.title, "Wide, as Corrected") << "the library's names, corrections included";
	EXPECT_EQ(t.album, "Our Album");
	EXPECT_EQ(pictures.size(), 1u) << "the album's picture for every track";
	EXPECT_FALSE(t.track_gain.known) << "mixed down: the loudness measured no longer holds";
	TrackRef ref;
	ref.path = wide.generic_string();
	std::unique_ptr<Source> source = open_source(ref);
	EXPECT_EQ(source->format().rate, 48000u);
	EXPECT_EQ(source->format().channels, 2u);
	EXPECT_EQ(test_files::read_all(*source).size() / source->format().frame_bytes(), six.size() / 18) << "every frame";
	ref.path = first.generic_string();
	source = open_source(ref);
	EXPECT_NEAR((double)(test_files::read_all(*source).size() / source->format().frame_bytes()), (44100.0 + 123) * 48000 / 44100, 1.0);

	PlaylistFile list;
	ASSERT_EQ(r.playlist_file, (out / "opus/For the Car.m3u8").generic_string());
	ASSERT_TRUE(read_playlist(r.playlist_file, list));
	ASSERT_EQ(list.entries.size(), 3u);
	EXPECT_EQ(list.entries[0].ref.path, first.generic_string());
	EXPECT_EQ(list.entries[2].ref.path, dsd.generic_string());

	// Again: what is there is left alone, unless asked. (Let go of first: on Windows a file that is
	// open cannot be replaced.)
	source.reset();
	const auto moved = tree.root.parent_path() / "converted-source-moved";
	fs::remove_all(moved);
	fs::rename(tree.root, moved);
	ASSERT_TRUE(tree.lib.relocate_root(tree.lib.look_at_relocation(tree.id, moved.generic_string())));
	r = convert_tracks(tree.lib, job);
	EXPECT_EQ(r.made, 0u);
	EXPECT_EQ(r.kept, 3u);
	fs::rename(moved, tree.root);
	ASSERT_TRUE(tree.lib.relocate_root(tree.lib.look_at_relocation(tree.id, tree.root.generic_string())));
	job.replace = true;
	r = convert_tracks(tree.lib, job);
	EXPECT_EQ(r.made, 3u);

	// FLAC: the same samples, the DSD made into PCM.
	job.folder = (out / "flac").generic_string();
	job.options = ConvertOptions{};
	job.playlist.clear();
	r = convert_tracks(tree.lib, job);
	for (const auto& [track, problem] : r.problems) ADD_FAILURE() << track << ": " << problem;
	EXPECT_EQ(r.made, 3u);
	ref.path = (out / "flac/Ann/Our Album/03 First_.flac").generic_string();
	source = open_source(ref);
	EXPECT_EQ(source->format().bits, 16u);
	EXPECT_TRUE(test_files::read_all(*source) == cd) << "sample for sample";
	ref.path = (out / "flac/Ann/Our Album/04 Wide, as Corrected.flac").generic_string();
	source = open_source(ref);
	EXPECT_EQ(source->format().channels, 6u);
	EXPECT_EQ(source->format().bits, 24u);
	const Bytes back = test_files::read_all(*source);
	ASSERT_EQ(back.size(), six.size() / 3 * 4);
	bool same = true;
	for (size_t i = 0; i < six.size() / 3 && same; ++i) same = std::memcmp(back.data() + i * 4 + 1, six.data() + i * 3, 3) == 0;
	EXPECT_TRUE(same) << "six channels, sample for sample";
	ASSERT_TRUE(read_tags(ref.path, t));
	EXPECT_TRUE(t.track_gain.known) << "not mixed: the loudness holds";
	ref.path = (out / "flac/Ann/Our Album/05 Dsd.flac").generic_string();
	source = open_source(ref);
	EXPECT_EQ(source->format().rate, 88200u);
	EXPECT_EQ(source->format().bits, 24u);
	EXPECT_FALSE(fs::exists(out / "flac/For the Car.m3u8"));
}

// A folder kept in step with what it was made for (a card for a player, a folder for a phone):
// what is up to date is left, what changed is made anew, what left the playlist is removed if it
// was made for it alone; files the converter did not make, or that were changed since, are
// never touched, nor anything outside the folder whatever its record says.
// "Made again" never writes over the library's own music. With the music folder chosen as the
// place and the same layout ("Album artist/Album/01 Title"), the file a track would be made into is
// often the very file it is made from, or another copy of the song the library holds: the first
// version made each again from itself (a lossy file a generation worse, a FLAC without what the
// converter leaves out), or wrote another file's music over it.
TEST(Convert, TheLibrarysOwnMusicIsNeverMadeAgain) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Tree tree("convert-own");
	tree.put("Ann/One/01 Apple.flac", song("Apple", "Ann", "One", 1));
	tree.put("Elsewhere/apple copy.flac", song("Apple", "Ann", "One", 1, "a copy"));
	tree.scan();
	const fs::path own = tree.root / "Ann/One/01 Apple.flac";
	const auto bytes = [](const fs::path& p) {
		std::ifstream in(p, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const std::string before = bytes(own);
	std::vector<int64_t> ids;
	for (const TrackRow& t : tree.lib.tracks_under(tree.id, "")) ids.push_back(t.id);
	ASSERT_EQ(ids.size(), 2u);
	const fs::path link = test_files::temp_dir() / "convert-own-link";
	fs::remove(link);
	std::error_code e;
	fs::create_directory_symlink(tree.root, link, e);
	for (const fs::path& folder : {tree.root, e ? tree.root : link}) {
		ConvertJob job;
		job.folder = folder.generic_string();
		job.helper = ARIETTA_PROBE_PATH;
		job.workers = 2;
		job.replace = true;
		for (const int64_t id : ids) {
			job.tracks = {id};
			const ConvertPlan plan = convert_plan(tree.lib, job);
			EXPECT_EQ(plan.library, 1u) << folder;
			EXPECT_EQ(plan.foreign + plan.fresh + plan.outdated, 0u) << folder;
			const ConvertReport r = convert_tracks(tree.lib, job);
			EXPECT_EQ(r.made, 0u) << folder;
			EXPECT_EQ(r.library, 1u) << folder;
			EXPECT_TRUE(bytes(own) == before) << folder << ": the library's file was written over";
		}
	}
	fs::remove(link, e);
}

// A playlist of that name in the folder chosen that the converter did not make (the listener's
// own on a phone or a card) is left as it is: the converter's goes beside it under a name of its
// own, and is the one written again next time. It wrote over any file of that name.
TEST(Convert, APlaylistOfTheSameNameThatIsThereIsLeftAlone) {
	const auto bytes_of = [](const std::string& path) {
		std::ifstream in(path, std::ios::binary);
		return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Tree tree("convert-list-there");
	tree.put("Ann/One/01 Apple.flac", song("Apple", "Ann", "One", 1));
	tree.put("Ann/One/02 Berry.flac", song("Berry", "Ann", "One", 2));
	tree.scan();
	const int64_t apple = tree.track_id("Apple"), berry = tree.track_id("Berry");
	ASSERT_NE(apple, 0);
	ASSERT_NE(berry, 0);
	const fs::path out = test_files::temp_dir() / "convert-list-there-out";
	fs::remove_all(out);
	fs::create_directories(out);
	const std::string own = "#EXTM3U\nMusic/Something of mine.mp3\n";
	test_files::write_file("convert-list-there-out/Car.m3u8", Bytes(own.begin(), own.end()));

	ConvertJob job;
	job.folder = out.generic_string();
	job.helper = ARIETTA_PROBE_PATH;
	job.workers = 2;
	job.playlist = "Car";
	job.tracks = {apple, berry};
	ConvertReport r = convert_tracks(tree.lib, job);
	for (const auto& [track, problem] : r.problems) ADD_FAILURE() << track << ": " << problem;
	EXPECT_EQ(bytes_of((out / "Car.m3u8").generic_string()), Bytes(own.begin(), own.end())) << "the listener's playlist was written over";
	EXPECT_EQ(r.playlist_file, (out / "Car (2).m3u8").generic_string());
	PlaylistFile list;
	ASSERT_TRUE(read_playlist(r.playlist_file, list));
	EXPECT_EQ(list.entries.size(), 2u);

	// Again, with a track less: its own playlist is written anew, and still nothing else.
	job.tracks = {apple};
	r = convert_tracks(tree.lib, job);
	EXPECT_EQ(r.playlist_file, (out / "Car (2).m3u8").generic_string());
	ASSERT_TRUE(read_playlist(r.playlist_file, list));
	EXPECT_EQ(list.entries.size(), 1u);
	EXPECT_EQ(bytes_of((out / "Car.m3u8").generic_string()), Bytes(own.begin(), own.end()));
	EXPECT_FALSE(fs::exists(out / "Car (3).m3u8"));

	// Its own changed by someone since: left as well, and another name taken.
	{
		std::ofstream((out / "Car (2).m3u8"), std::ios::app) << "Music/Added by hand.mp3\n";
	}
	const Bytes changed = bytes_of((out / "Car (2).m3u8").generic_string());
	r = convert_tracks(tree.lib, job);
	EXPECT_EQ(bytes_of((out / "Car (2).m3u8").generic_string()), changed);
	EXPECT_EQ(r.playlist_file, (out / "Car (3).m3u8").generic_string());
}

TEST(Convert, AFolderKeptInStepWithWhatItWasMadeFor) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Tree tree("convert-step");
	tree.put("Ann/One/01 Apple.flac", song("Apple", "Ann", "One", 1));
	tree.put("Ann/One/02 Berry.flac", song("Berry", "Ann", "One", 2));
	tree.put("Ann/One/03 Cherry.flac", song("Cherry", "Ann", "One", 3));
	tree.put("Bea/Lone/01 Date.flac", song("Date", "Bea", "Lone", 1));
	tree.scan();
	const int64_t apple = tree.track_id("Apple"), berry = tree.track_id("Berry"), cherry = tree.track_id("Cherry"), date = tree.track_id("Date");
	for (const int64_t id : {apple, berry, cherry, date}) ASSERT_NE(id, 0);
	const fs::path out = test_files::temp_dir() / "convert-step-out";
	fs::remove_all(out);
	fs::create_directories(out / "Mine");
	test_files::write_file("convert-step-out/Mine/own.flac", {1, 2, 3});
	test_files::write_file("convert-step-outside.flac", {1, 2, 3, 4});
	const fs::path one = out / "Ann/One", lone = out / "Bea/Lone";

	ConvertJob job;
	job.folder = out.generic_string();
	job.helper = ARIETTA_PROBE_PATH;
	job.workers = 2;
	job.in_step = true;
	const auto run = [&](std::vector<int64_t> tracks, const std::string& owner) {
		job.tracks = tracks;
		job.owners.assign(tracks.size(), owner);
		ConvertReport r = convert_tracks(tree.lib, job);
		for (const auto& [track, problem] : r.problems) ADD_FAILURE() << track << ": " << problem;
		return r;
	};

	// The playlist: a track twice is one file, and twice in the playlist written beside them.
	job.playlist = "Car";
	ConvertReport r = run({apple, berry, date, apple}, "playlist:7");
	EXPECT_EQ(r.made, 3u);
	EXPECT_TRUE(fs::exists(one / "01 Apple.flac"));
	EXPECT_TRUE(fs::exists(lone / "01 Date.flac"));
	EXPECT_TRUE(fs::exists(out / ".arietta-converted"));
	PlaylistFile list;
	ASSERT_TRUE(read_playlist(r.playlist_file, list));
	EXPECT_EQ(list.entries.size(), 4u);
	job.playlist.clear();

	// Asked again as it is: nothing to do.
	job.tracks = {apple, berry, date};
	job.owners.assign(3, "playlist:7");
	ConvertPlan plan = convert_plan(tree.lib, job);
	EXPECT_EQ(plan.tracks, 3u);
	EXPECT_EQ(plan.current, 3u);
	EXPECT_EQ(plan.fresh + plan.outdated + plan.foreign + plan.removed, 0u);

	// An album into the same folder: Apple is made for both now, Cherry is new.
	r = run({apple, cherry}, "album:3");
	EXPECT_EQ(r.made, 1u);
	EXPECT_EQ(r.kept, 1u);

	// Apple and Date leave the playlist: Date was made for it alone and goes, with its folders;
	// Apple stays for the album.
	job.tracks = {berry, cherry};
	job.owners.assign(2, "playlist:7");
	plan = convert_plan(tree.lib, job);
	EXPECT_EQ(plan.current, 2u) << "Cherry, made for the album, is the playlist's too";
	EXPECT_EQ(plan.removed, 1u);
	r = run({berry, cherry}, "playlist:7");
	EXPECT_EQ(r.made, 0u);
	EXPECT_EQ(r.removed, 1u);
	EXPECT_TRUE(fs::exists(one / "01 Apple.flac"));
	EXPECT_FALSE(fs::exists(lone / "01 Date.flac"));
	EXPECT_FALSE(fs::exists(out / "Bea")) << "the folders it leaves empty go with it";
	EXPECT_TRUE(fs::exists(out / "Mine/own.flac")) << "what the converter did not make is never touched";

	// Not in step: nothing is removed.
	job.in_step = false;
	r = run({cherry}, "playlist:7");
	EXPECT_EQ(r.removed, 0u);
	EXPECT_TRUE(fs::exists(one / "02 Berry.flac"));
	job.in_step = true;

	// The music changed, and a name was put right (another name, so another file: the old one goes).
	tree.put("Ann/One/02 Berry.flac", song("Berry", "Ann", "One", 2, "remastered"));
	tree.lib.correct(cherry, "title", "Cherry Red");
	tree.scan();
	job.tracks = {berry, cherry};
	job.owners.assign(2, "playlist:7");
	plan = convert_plan(tree.lib, job);
	EXPECT_EQ(plan.outdated, 1u);
	EXPECT_EQ(plan.fresh, 1u);
	r = run({berry, cherry}, "playlist:7");
	EXPECT_EQ(r.made, 2u);
	EXPECT_TRUE(fs::exists(one / "03 Cherry Red.flac"));
	EXPECT_TRUE(fs::exists(one / "03 Cherry.flac")) << "still the album's";
	r = run({apple}, "album:3");
	EXPECT_EQ(r.removed, 1u);
	EXPECT_FALSE(fs::exists(one / "03 Cherry.flac"));

	// A file changed since it was made is nobody's to remove or make anew.
	{
		std::FILE* f = std::fopen((one / "02 Berry.flac").generic_string().c_str(), "ab");
		ASSERT_NE(f, nullptr);
		std::fputc(0, f);
		std::fclose(f);
	}
	job.tracks = {berry};
	job.owners = {"playlist:7"};
	EXPECT_EQ(convert_plan(tree.lib, job).foreign, 1u);
	r = run({cherry}, "playlist:7");
	EXPECT_EQ(r.removed, 0u);
	EXPECT_TRUE(fs::exists(one / "02 Berry.flac"));

	// A record that names something outside the folder is not believed.
	{
		std::FILE* f = std::fopen((out / ".arietta-converted").generic_string().c_str(), "ab");
		ASSERT_NE(f, nullptr);
		std::fputs("../convert-step-outside.flac\t0123456789abcdef\t4\tplaylist:7\n", f);
		std::fputs("Mine/../../convert-step-outside.flac\t0123456789abcdef\t4\tplaylist:7\n", f);
		std::fclose(f);
	}
	r = run({cherry}, "playlist:7");
	EXPECT_TRUE(fs::exists(test_files::temp_dir() / "convert-step-outside.flac"));
	EXPECT_EQ(r.removed, 0u);
}

TEST(Loudness, WhatWasMeasuredGoesIntoTheFilesWhenAsked) {
	Tree tree("loudness-into-files");
	const auto tone = [](double dbfs, double seconds = 3.0) {
		const double amplitude = std::pow(10.0, dbfs / 20.0);
		Bytes pcm((size_t)(seconds * 44100) * 4);
		for (size_t f = 0; f < pcm.size() / 4; ++f) {
			const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)f / 44100.0) * amplitude * 32767.0);
			std::memcpy(pcm.data() + f * 4, &v, 2);
			std::memcpy(pcm.data() + f * 4 + 2, &v, 2);
		}
		return test_files::wav(2, 44100, 16, pcm);
	};
	tree.put("Band - Loud and Quiet (2001)/01 - Loud.wav", tone(-20));
	tree.put("Band - Loud and Quiet (2001)/02 - Quiet.wav", tone(-30));
	tree.put("Band - Other (2002)/01 - Unmeasured.wav", tone(-14));
	tree.put("Band - Other (2002)/a.dsf", test_files::dsf_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"Dsd"})}, 3)));
	tree.scan();
	EXPECT_TRUE(tree.lib.loudness_tags_work().empty()) << "nothing is measured yet";

	MeasureOptions measure;
	measure.helper = ARIETTA_PROBE_PATH;
	measure.workers = 2;
	measure_library(tree.lib, measure);
	// Measured, but the second album is not as it is now: it gained a track since.
	tree.put("Band - Other (2002)/02 - Later.wav", tone(-14));
	tree.scan();

	const std::vector<Library::NamesWork> work = tree.lib.loudness_tags_work();
	ASSERT_EQ(work.size(), 2u);
	const auto value = [&](const Library::NamesWork& w, const std::string& field) {
		for (const auto& [f, v] : w.names)
			if (f == field) return parse_number(v, -999);
		return -999.0;
	};
	TrackRow loud, quiet;
	ASSERT_TRUE(tree.lib.track(tree.track_id("Loud"), loud));
	ASSERT_TRUE(tree.lib.track(tree.track_id("Quiet"), quiet));
	for (const Library::NamesWork& w : work) {
		ASSERT_EQ(w.names.size(), 4u);
		const TrackRow& t = w.path.ends_with("Loud.wav") ? loud : quiet;
		EXPECT_NEAR(value(w, "track_gain"), t.loudness.track_gain_db, 0.005) << w.path;
		EXPECT_NEAR(value(w, "track_peak"), t.loudness.track_peak, 0.000001) << w.path;
		EXPECT_NEAR(value(w, "album_gain"), loud.loudness.album_gain_db, 0.005) << w.path;
		EXPECT_NEAR(value(w, "album_peak"), loud.loudness.album_peak, 0.000001) << w.path;
	}
	NamesResult plan = names_plan(tree.lib, 0, 0, Written::Loudness);
	EXPECT_EQ(plan.written, 2u);
	EXPECT_TRUE(plan.kept.empty());

	NamesOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.what = Written::Loudness;
	const NamesResult written = write_library_names(tree.lib, 0, 0, options);
	EXPECT_EQ(written.written, 2u);
	EXPECT_TRUE(written.kept.empty()) << (written.kept.empty() ? "" : written.kept[0].second);
	EXPECT_TRUE(tree.lib.loudness_tags_work().empty()) << "the library notes what the files say now";
	tree.scan();
	EXPECT_TRUE(tree.lib.loudness_tags_work().empty()) << "and the files read again say it";
	Tags t;
	ASSERT_TRUE(read_tags((tree.root / "Band - Loud and Quiet (2001)/02 - Quiet.wav").generic_string(), t));
	EXPECT_NEAR(t.track_gain.db, quiet.loudness.track_gain_db, 0.005);
	EXPECT_NEAR(t.album_gain.db, loud.loudness.album_gain_db, 0.005);
	EXPECT_NEAR(t.album_gain.peak, loud.loudness.album_peak, 0.000001);
	EXPECT_TRUE(quiet.measured);
	ASSERT_TRUE(tree.lib.track(tree.track_id("Quiet"), quiet));
	EXPECT_TRUE(quiet.measured) << "the measurement stays with the track whose file was written";

	// The second album measured as it is now: its two tracks are due.
	measure_library(tree.lib, measure);
	EXPECT_EQ(tree.lib.loudness_tags_work().size(), 2u);
	EXPECT_EQ(names_plan(tree.lib, 0, 0, Written::Loudness).written, 2u);
}

TEST(Scanner, DiscImagesFoldersInsideFoldersAndLinks) {
	Tree tree("scan-more");
	tree.fill();
	// A disc image with two areas.
	sacd_test::ImageSpec stereo, surround;
	stereo.tracks = {{2, 4, "Disc One"}, {6, 4, "Disc Two"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	stereo.album_title = "On Disc";
	stereo.album_artist = "Disc Artist";
	surround.channels = 6;
	surround.tracks = stereo.tracks;
	surround.frames.assign(10, std::vector<uint8_t>(4704 * 6, 0x69));
	const sacd_test::Image image = sacd_test::write_image("scan-more-disc.iso", stereo, &surround);
	fs::create_directories(tree.root / "discs");
	fs::rename(image.path, tree.root / "discs/On Disc.iso");
	// Links to folders, where this user may make them (on Windows only some may).
	bool links = true;
	const auto link = [&](const fs::path& to, const fs::path& at) {
		std::error_code ec;
		fs::create_directory_symlink(to, at, ec);
		if (ec) links = false;
	};
	// Links that lead back into the folder: not followed, or the same files would come twice (or for ever).
	link(tree.root, tree.root / "Blondie/loop");
	link(tree.root / "Blondie/Autoamerican", tree.root / "Blondie/same again");
	// A link that leads out of it, to music kept elsewhere: followed, once.
	const fs::path elsewhere = test_files::temp_dir() / "scan-more-elsewhere";
	fs::remove_all(elsewhere);
	fs::create_directories(elsewhere / "sub");
	{
		const test_files::Bytes linked_song = song("Linked In", "Elsewhere", "Outside", 1);
		std::FILE* f = std::fopen((elsewhere / "sub/linked.flac").generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(linked_song.data(), 1, linked_song.size(), f);
		std::fclose(f);
	}
	link(elsewhere, tree.root / "outside");
	link(elsewhere / "sub", tree.root / "outside again");
	link(tree.root, elsewhere / "and back");
	const unsigned linked = links ? 1 : 0;                          // the file that is reached only by a link
	// A library folder inside another: its files belong to it alone.
	const int64_t inner = tree.lib.add_root((tree.root / "Talking Heads").generic_string());
	ScanResult r = tree.scan();
	EXPECT_EQ(r.found, 6u + linked);
	EXPECT_EQ(r.added, 6u + linked);
	EXPECT_EQ(tree.lib.known_files(inner).size(), 2u);
	EXPECT_EQ(tree.lib.known_files(tree.id).size(), 4u + linked);
	EXPECT_EQ(tree.lib.summary().tracks, 7 + (int)linked);          // the files and the two tracks of the disc, each once
	EXPECT_EQ(tree.track_id("Linked In") != 0, links);
	const SearchResult found = tree.lib.search("on disc");
	ASSERT_EQ(found.albums.size(), 1u);
	EXPECT_EQ(found.albums[0].artist, "Disc Artist");
	EXPECT_EQ(found.albums[0].tracks, 2);
	EXPECT_EQ(found.albums[0].channels, 6);
	EXPECT_EQ(found.albums[0].format, "DSD64");
	const std::vector<TrackRow> forms = tree.lib.album_tracks(found.albums[0].id, true);
	ASSERT_EQ(forms.size(), 4u);
	EXPECT_EQ(forms[0].ref().subtrack, 0);
	EXPECT_EQ(forms[3].ref().area, TrackRef::Area::Multichannel);
	EXPECT_EQ(forms[3].path, (tree.root / "discs/On Disc.iso").generic_string());

	// Scanning one folder only.
	tree.put("Talking Heads/Remain in Light/03.flac", song("The Great Curve", "Talking Heads", "Remain in Light", 3));
	tree.put("Blondie/new.flac", song("New", "Blondie", "Singles", 1));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.only_root = inner;
	r = scan(tree.lib, options);
	EXPECT_EQ(r.found, 3u);
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(tree.track_id("New"), 0);
	EXPECT_NE(tree.track_id("The Great Curve"), 0);
}

// --- Corrections: what the listener says a track is, kept in the library over what the file says ---

// Many tracks in one question: by their numbers, and all the tracks of many albums.
TEST(Scanner, ManyTracksAreAskedForInOneQuestion) {
	Tree c("many-at-once");
	for (const char* album : {"Red", "Green", "Blue"})
		for (int track = 1; track <= 3; ++track) c.put(std::string("Band/") + album + "/0" + std::to_string(track) + ".flac", song(std::string(album) + " " + std::to_string(track), "Band", album, track));
	c.scan();
	std::vector<int64_t> ids, albums;
	for (const AlbumRow& a : c.lib.albums()) {
		albums.push_back(a.id);
		for (const TrackRow& t : c.lib.album_tracks(a.id)) ids.push_back(t.id);
	}
	ASSERT_EQ(ids.size(), 9u);
	// By their numbers: those that are tracks, each once; none for a number that is nobody's.
	std::vector<int64_t> asked = {ids[7], ids[0], 987654, ids[3]};
	std::vector<TrackRow> got = c.lib.tracks(asked);
	ASSERT_EQ(got.size(), 3u);
	std::vector<int64_t> found;
	for (const TrackRow& t : got) found.push_back(t.id);
	std::sort(found.begin(), found.end());
	std::sort(asked.begin(), asked.end());
	EXPECT_EQ(found, (std::vector<int64_t>{asked[0], asked[1], asked[2]}));
	EXPECT_TRUE(c.lib.tracks({}).empty());
	// More than go into one statement.
	std::vector<int64_t> many;
	for (int i = 0; i < 9001; ++i) many.push_back(ids[(size_t)i % ids.size()] + (i < 9 ? 0 : 1000000 + i));
	EXPECT_EQ(c.lib.tracks(many).size(), 9u);
	// The tracks of albums: each album's together and in its order; of all albums, or of those named.
	const std::vector<TrackRow> all = c.lib.tracks_of_albums();
	ASSERT_EQ(all.size(), 9u);
	for (size_t i = 0; i + 1 < all.size(); ++i) {
		EXPECT_LE(all[i].album_id, all[i + 1].album_id);
		if (all[i].album_id == all[i + 1].album_id) EXPECT_LT(all[i].track, all[i + 1].track);
	}
	const std::vector<TrackRow> two = c.lib.tracks_of_albums({albums[2], albums[0]});
	ASSERT_EQ(two.size(), 6u);
	for (const TrackRow& t : two) EXPECT_NE(t.album_id, albums[1]);
}

TEST(Corrections, WhatTheListenerSaysGoesOverWhatTheFileSays) {
	Tree tree("corr-basic");
	tree.put("Band/Record/01.flac", song("Frist Song", "Band", "Record", 1));
	tree.put("Band/Record/02.flac", song("Second Song", "Band", "Record", 2));
	tree.scan();
	const int64_t one = tree.track_id("Frist Song");
	ASSERT_NE(one, 0);
	tree.lib.set_rating(one, 8);
	tree.lib.count_play(one);
	// Only what a correction can be about, and only of a track that is there.
	EXPECT_FALSE(tree.lib.correct(one, "bitrate", "9000"));
	EXPECT_FALSE(tree.lib.correct(one, "", "x"));
	EXPECT_FALSE(tree.lib.correct(987654, "title", "x"));
	EXPECT_TRUE(Library::can_correct("albumartist"));
	EXPECT_TRUE(tree.lib.correct(one, "title", "  First Song "));
	EXPECT_EQ(tree.lib.corrections(one), (std::vector<std::pair<std::string, std::string>>{{"title", "First Song"}}));
	// It takes effect when the file is read, which the next scan does for this file and no other.
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "Frist Song");
	ScanResult r = tree.scan();
	EXPECT_EQ(r.changed, 1u);
	EXPECT_EQ(r.unchanged, 1u);
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "First Song");
	EXPECT_EQ(row.rating, 8);
	EXPECT_EQ(row.play_count, 1);
	EXPECT_EQ(tree.track_titles(), (Names{"First Song", "Second Song"}));
	EXPECT_TRUE(tree.lib.search("frist").tracks.empty());              // it is found by what it is called now
	EXPECT_EQ(tree.lib.search("first").tracks.size(), 1u);
	r = tree.scan();
	EXPECT_EQ(r.changed, 0u);                                          // and that was that
	// Another program tags the file anew, wrong in another way: the correction is still over it.
	tree.put("Band/Record/01.flac", song("Fisrt Song", "Band", "Record", 1, "tagged again"));
	tree.scan();
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "First Song");
	EXPECT_EQ(row.rating, 8);
	// The file under another name: the same track, corrected as before.
	fs::rename(tree.root / "Band/Record/01.flac", tree.root / "Band/Record/01 - first.flac");
	r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "First Song");
	EXPECT_NE(row.path.find("01 - first.flac"), std::string::npos);
	// Taken back: what the file says.
	tree.lib.uncorrect(one, "title");
	EXPECT_TRUE(tree.lib.corrections(one).empty());
	tree.scan();
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "Fisrt Song");
	EXPECT_EQ(row.rating, 8);
}

// A second connection writes while a scan writes on the first, as in the app (the window's, the
// scan's, an import's): ratings, corrections and a playlist's entries given meanwhile are all
// kept, none of them fails for waiting, and the scan is whole. (One test had two connections
// on one file, and it only looked at the beginning of a change.)
TEST(Scanner, AnotherConnectionWritesWhileAScanRuns) {
	const fs::path dir = test_files::temp_dir() / "scan-two-connections";
	fs::remove_all(dir);
	const fs::path music = dir / "music";
	const std::string db = (dir / "library.db").generic_string();
	int tick = 0;
	const auto put_album = [&](int n) {
		for (int t = 1; t <= 10; ++t) {
			const fs::path path = music / ("Artist " + std::to_string(n)) / ("Album " + std::to_string(n)) / ("0" + std::to_string(t - 1) + ".flac");
			fs::create_directories(path.parent_path());
			const Bytes data = song("Song " + std::to_string(n) + "-" + std::to_string(t), "Artist " + std::to_string(n), "Album " + std::to_string(n), t);
			std::ofstream(path, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
			static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
			fs::last_write_time(path, base + std::chrono::seconds(10 * ++tick));
		}
	};
	for (int n = 0; n < 20; ++n) put_album(n);
	Library a(db);
	a.add_root(music.generic_string());
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 2;
	options.step_seconds = 0.05;            // the scan writes often, so the two meet often
	scan(a, options);
	std::vector<int64_t> ids;
	for (const TrackRow& t : a.tracks_of_albums()) ids.push_back(t.id);
	ASSERT_EQ(ids.size(), 200u);
	for (int n = 20; n < 40; ++n) put_album(n);

	Library b(db);
	const int64_t list = b.add_playlist("Meanwhile");
	std::atomic<bool> done{false};
	ScanResult result;
	std::string scan_failed;
	std::thread scanning([&] {
		try {
			result = scan(a, options);
		} catch (const std::exception& e) {
			scan_failed = e.what();
		}
		done = true;
	});
	std::vector<std::string> failures;
	std::map<int64_t, int> rated;
	size_t added = 0;
	for (size_t round = 0; !done.load() || round < ids.size(); ++round) {
		const int64_t t = ids[round % ids.size()];
		// A breath between rounds, as between a listener's clicks: without it this loop takes the
		// write lock again within microseconds of letting go of it, and SQLite's busy handler, which
		// looks again only after 1 to 100 ms, starved the scan for its five seconds on GitHub's
		// runner (the first public CI run, 2026-12-15). Rounds still meet the scan's writes hundreds
		// of times.
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		try {
			const int rating = 1 + (int)(round % 10);
			b.set_rating(t, rating);
			rated[t] = rating;
			if (!b.correct(t, "genre", "Round " + std::to_string(round))) failures.push_back("a correction was not taken");
			b.add_to_playlist(list, {PlaylistAddition{t, {}, {}, {}, {}, 0}});
			++added;
		} catch (const std::exception& e) {
			failures.push_back(e.what());
		}
	}
	scanning.join();
	EXPECT_EQ(scan_failed, "");
	EXPECT_TRUE(failures.empty()) << failures.size() << " failed, the first: " << failures.front();
	EXPECT_EQ(result.added, 200u);
	EXPECT_TRUE(result.unreadable.empty());
	// The scan is whole, and nothing the other connection did is lost.
	Library look(db);
	EXPECT_EQ(look.tracks_of_albums().size(), 400u);
	for (const TrackRow& t : look.tracks(ids)) {
		ASSERT_TRUE(rated.count(t.id)) << t.title;
		EXPECT_EQ(t.rating, rated[t.id]) << t.title;
		const auto said = look.corrections(t.id);
		EXPECT_EQ(said.size(), 1u) << t.title;
	}
	EXPECT_EQ(look.playlist_entries(list).size(), added);
	std::printf("(%zu rounds of rating, correcting and adding while the scan ran)\n", added);
}

namespace {

// From the nth write to any of the library's tables on, every write fails ("made to fail"), as on
// a disk that has filled up, until heal() takes the triggers away. A count kept in the file:
// a write that fails takes back what it counted, so once it is reached it stays reached.
void fail_from_write(const std::string& db, int64_t n) {
	Db d(db);
	d.exec(("CREATE TABLE fault_at (n INTEGER); INSERT INTO fault_at VALUES (" + std::to_string(n) + ")").c_str());
	std::vector<std::string> tables;
	{
		Statement s = d.prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite%' AND name NOT LIKE 'track_search%'"
		                        " AND name <> 'fault_at' AND sql NOT LIKE 'CREATE VIRTUAL%'");
		while (s.step()) tables.push_back(s.text(0));
	}
	for (const std::string& t : tables)
		for (const char* what : {"INSERT", "UPDATE", "DELETE"})
			d.exec(("CREATE TRIGGER fault_" + t + "_" + what + " BEFORE " + what + " ON " + t +
			        " BEGIN SELECT RAISE(ABORT, 'made to fail') WHERE (SELECT n FROM fault_at) <= 1; UPDATE fault_at SET n = n - 1; END")
			           .c_str());
}
int64_t writes_left(const std::string& db) {
	Db d(db);
	Statement s = d.prepare("SELECT n FROM fault_at");
	return s.step() ? s.integer(0) : 0;
}
void heal(const std::string& db) {
	Db d(db);
	std::vector<std::string> triggers;
	{
		Statement s = d.prepare("SELECT name FROM sqlite_master WHERE type = 'trigger' AND name LIKE 'fault%'");
		while (s.step()) triggers.push_back(s.text(0));
	}
	for (const std::string& t : triggers) d.exec(("DROP TRIGGER " + t).c_str());
	d.exec("DROP TABLE fault_at");
}
// What the library holds, as the window would show it (no numbers of rows, no times).
std::string described(Library& lib) {
	std::vector<std::string> lines;
	const LibrarySummary s = lib.summary();
	lines.push_back("0 " + std::to_string(s.tracks) + " tracks, " + std::to_string(s.albums) + " albums, " + std::to_string(s.artists) + " artists, " + std::to_string(s.files) +
	                " files, " + std::to_string(s.missing_files) + " missing, " + std::to_string(s.unreadable_files) + " unreadable");
	for (const AlbumRow& a : lib.albums())
		lines.push_back("album " + a.title + " | " + a.artist + " | " + std::to_string(a.year) + " | " + std::to_string(a.tracks) + " | " + fs::path(a.cover).filename().generic_string());
	for (const TrackRow& t : lib.tracks_of_albums())
		lines.push_back("track " + t.path + " | " + t.title + " | " + t.artist + " | " + t.album + " | " + t.album_artist + " | " + std::to_string(t.track) + " | " + std::to_string(t.rating) +
		                (t.present ? "" : " | gone"));
	for (const PlaylistRow& p : lib.playlists()) {
		std::string line = "list " + p.name + ":";
		for (const PlaylistEntry& e : lib.playlist_entries(p.id)) line += " " + e.track.title + (e.there ? "" : " (gone)");
		lines.push_back(line);
	}
	lines.push_back("search " + std::to_string(lib.search("Song").tracks.size()));
	std::sort(lines.begin(), lines.end());
	std::string out;
	for (const std::string& l : lines) out += l + "\n";
	return out;
}

}  // namespace

// A scan that fails at any write (a disk full, a file locked by another program) leaves a library
// that the next scan makes whole: for every n, the scan with its nth write and every one after it
// failing, then the same scan again with the fault gone, gives the library a scan without a fault
// gives. The scan writes in steps, so it keeps what it has; what it had not written is read
// again. (One test made one of the library's functions fail at one of its writes.)
TEST(Scanner, AScanThatFailsAtAnyWriteIsMadeWholeByTheNext) {
	const fs::path dir = test_files::temp_dir() / "scan-fails-at-a-write";
	fs::remove_all(dir);
	const fs::path music = dir / "music";
	int tick = 0;
	const auto put = [&](const std::string& inside, const Bytes& data) {
		const fs::path path = music / inside;
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
		static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
		fs::last_write_time(path, base + std::chrono::seconds(10 * ++tick));
	};
	for (int t = 1; t <= 3; ++t) put("Band A/First/0" + std::to_string(t) + ".flac", song("Song A" + std::to_string(t), "Band A", "First", t));
	for (int t = 1; t <= 2; ++t) put("Band B/Second/0" + std::to_string(t) + ".flac", song("Song B" + std::to_string(t), "Band B", "Second", t));
	put("Band C/Third/01.flac", song("Song C1", "Band C", "Third", 1));
	const std::string before = (dir / "before.db").generic_string();
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 2;
	options.step_seconds = 0;                 // a step after every file: a failure falls between steps too
	{
		Library lib(before);
		lib.add_root(music.generic_string());
		scan(lib, options);
		ASSERT_EQ(lib.tracks_of_albums().size(), 6u);
		for (const TrackRow& t : lib.tracks_of_albums())
			if (t.title == "Song A1") lib.set_rating(t.id, 8);
	}
	// What the next scan finds: an album added with its picture, a file tagged anew, one gone, one
	// renamed, and a playlist.
	for (int t = 1; t <= 2; ++t) put("Band D/Fourth/0" + std::to_string(t) + ".flac", song("Song D" + std::to_string(t), "Band D", "Fourth", t));
	put("Band D/Fourth/cover.jpg", Bytes{0xff, 0xd8, 0xff, 0xd9});
	put("Band A/First/02.flac", song("Song A2 Again", "Band A", "First", 2));
	fs::remove(music / "Band B/Second/02.flac");
	fs::rename(music / "Band C/Third/01.flac", music / "Band C/Third/01 Renamed.flac");
	const std::string list = "#EXTM3U\nBand A/First/01.flac\nBand D/Fourth/01.flac\n";
	put("mix.m3u", Bytes(list.begin(), list.end()));
	ASSERT_FALSE(fs::exists(before + "-wal"));
	const auto copy = [&](const std::string& name) {
		const std::string to = (dir / name).generic_string();
		for (const char* end : {"", "-wal", "-shm"}) fs::remove(to + end);
		fs::copy_file(before, to);
		return to;
	};
	std::string whole;
	{
		Library lib(copy("whole.db"));
		scan(lib, options);
		whole = described(lib);
	}
	ASSERT_NE(whole.find("Song A2 Again"), std::string::npos) << whole;
	ASSERT_NE(whole.find("list mix: Song A1 Song D1"), std::string::npos) << whole;
	// How many writes the scan makes.
	int64_t writes = 0;
	{
		const std::string db = copy("count.db");
		fail_from_write(db, 1000000);
		{
			Library lib(db);
			scan(lib, options);
		}
		writes = 1000000 - writes_left(db);
	}
	ASSERT_GT(writes, 20);
	int failed = 0;
	for (int64_t n = 1; n <= writes; ++n) {
		SCOPED_TRACE("failing from write " + std::to_string(n) + " of " + std::to_string(writes));
		const std::string db = copy("run.db");
		fail_from_write(db, n);
		bool threw = false;
		{
			Library lib(db);
			try {
				scan(lib, options);
			} catch (const DbError& e) {
				threw = true;
				EXPECT_NE(std::string(e.what()).find("made to fail"), std::string::npos) << e.what();
			}
		}
		EXPECT_TRUE(threw) << "the scan said nothing of a write that failed";
		failed += threw;
		heal(db);
		Library lib(db);
		scan(lib, options);
		ASSERT_EQ(described(lib), whole);
	}
	std::printf("(%lld writes, the scan failed at each and was made whole)\n", (long long)writes);
}

#ifndef _WIN32
// The command line keeps corrections only where every one it is given can be kept: with one field
// it does not know after another, it kept the first, said that it had failed, and did not scan.
TEST(Corrections, TheCommandLineKeepsNoneWhereOneIsWrong) {
	const fs::path dir = test_files::temp_dir() / "corr-cli";
	fs::remove_all(dir);
	fs::create_directories(dir / "music");
	{
		std::ofstream out(dir / "music" / "01.flac", std::ios::binary);
		const Bytes data = song("Frist Song", "Band", "Record", 1);
		out.write((const char*)data.data(), (std::streamsize)data.size());
	}
	const std::string db = (dir / "library.db").generic_string();
	int64_t album = 0, track = 0;
	{
		Library lib(db);
		lib.add_root((dir / "music").generic_string());
		ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		ASSERT_EQ(scan(lib, options).added, 1u);
		for (const TrackRow& t : lib.search("Frist").tracks) track = t.id, album = t.album_id;
	}
	ASSERT_NE(track, 0);
	const auto run = [&](const std::string& fields) {
		const std::string command = "'" ARIETTA_LIBRARY_TOOL "' --db '" + db + "' correct " + std::to_string(album) + " 1 " + fields + " >/dev/null 2>&1";
		const int status = std::system(command.c_str());
		return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	};
	EXPECT_EQ(run("title=Right artst=X"), 2);
	{
		Library lib(db);
		EXPECT_TRUE(lib.corrections(track).empty()) << "kept though it said that it failed";
	}
	EXPECT_EQ(run("title=Right 'artist=Other Band'"), 0);
	Library lib(db);
	EXPECT_EQ(lib.corrections(track), (std::vector<std::pair<std::string, std::string>>{{"artist", "Other Band"}, {"title", "Right"}}));
	TrackRow row;
	ASSERT_TRUE(lib.track(track, row));
	EXPECT_EQ(row.title, "Right");
}
#endif

TEST(Corrections, AnAlbumUnderAnotherNameAndArtistsOneByOne) {
	Tree tree("corr-album");
	tree.put("x/01.flac", song("One", "Bnad", "Recrod", 1));
	tree.put("x/02.flac", song("Two", "Bnad", "Recrod", 2));
	tree.put("x/03.flac", song("Three", "Bnad", "Recrod", 3));
	tree.put("y/01.flac", song("Elsewhere", "Others", "Another", 1));
	tree.scan();
	ASSERT_EQ(tree.lib.albums().size(), 2u);
	const int64_t two = tree.track_id("Two");
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(two, row));
	const int64_t was = row.album_id;
	EXPECT_EQ(tree.lib.corrected_in_album(was), 0);
	EXPECT_FALSE(tree.lib.correct_album(was, "colour", "red"));
	EXPECT_FALSE(tree.lib.correct_album(424242, "album", "x"));
	EXPECT_TRUE(tree.lib.correct_album(was, "album", "Record"));
	EXPECT_TRUE(tree.lib.correct_album(was, "albumartist", "The Band"));
	EXPECT_TRUE(tree.lib.correct_album(was, "artist", "The Band"));
	EXPECT_TRUE(tree.lib.correct_album(was, "date", "1975-03"));
	EXPECT_TRUE(tree.lib.correct_album(was, "genre", "Rock; Blues;  ; Rock"));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.changed, 3u);
	// One album still, under its right name; the one with the wrong name is not left behind.
	const std::vector<AlbumRow> albums = tree.lib.albums();
	ASSERT_EQ(albums.size(), 2u);
	ASSERT_TRUE(tree.lib.track(two, row));
	AlbumRow album;
	for (const AlbumRow& a : albums)
		if (a.id == row.album_id) album = a;
	EXPECT_EQ(album.title, "Record");
	EXPECT_EQ(album.artist, "The Band");
	EXPECT_EQ(album.year, 1975);
	EXPECT_EQ(album.tracks, 3);
	EXPECT_EQ(tree.lib.corrected_in_album(album.id), 3);
	EXPECT_EQ(row.artist, "The Band");
	EXPECT_EQ(row.album, "Record");
	Names genres;
	for (const GenreRow& g : tree.lib.genres()) genres.push_back(g.name);
	EXPECT_EQ(genres, (Names{"Blues", "Rock"}));
	EXPECT_TRUE(tree.lib.search("bnad").tracks.empty());
	EXPECT_TRUE(tree.lib.search("recrod").albums.empty());
	EXPECT_EQ(tree.lib.search("record").albums.size(), 1u);
	// Two artists on one track: each is one, and the line shows both.
	EXPECT_TRUE(tree.lib.correct(two, "artist", "The Band; A Guest"));
	tree.scan();
	ASSERT_TRUE(tree.lib.track(two, row));
	EXPECT_EQ(row.artist, "The Band, A Guest");
	EXPECT_EQ(tree.lib.search("guest").tracks.size(), 1u);
	// "None", over what the file says: a track of no album.
	EXPECT_TRUE(tree.lib.correct(two, "album", ""));
	tree.scan();
	ASSERT_TRUE(tree.lib.track(two, row));
	EXPECT_EQ(row.album_id, 0);
	EXPECT_EQ(tree.lib.album_tracks(album.id).size(), 2u);
	// All of it taken back for the album's tracks, and the one outside it by itself.
	tree.lib.uncorrect_album(album.id);
	tree.lib.uncorrect(two);
	tree.scan();
	ASSERT_TRUE(tree.lib.track(two, row));
	EXPECT_EQ(row.album, "Recrod");
	EXPECT_EQ(row.artist, "Bnad");
	EXPECT_EQ(tree.lib.album_tracks(row.album_id).size(), 3u);
	EXPECT_EQ(tree.lib.albums().size(), 2u);
	EXPECT_EQ(tree.lib.corrected_in_album(row.album_id), 0);
}

TEST(Corrections, ATrackOfADiscImageAndANameThatWasGuessed) {
	Tree tree("corr-disc");
	sacd_test::ImageSpec stereo;
	stereo.tracks = {{2, 4, "Trakc One"}, {6, 4, "Track Two"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	stereo.album_title = "On Disc";
	stereo.album_artist = "Disc Artist";
	const sacd_test::Image image = sacd_test::write_image("corr-disc.iso", stereo);
	fs::create_directories(tree.root / "discs");
	fs::copy_file(image.path, tree.root / "discs/disc.iso");
	tree.put("Nina Example - Evenings (1971)/03 - Laet.wav", test_files::wav(2, 44100, 16, Bytes(44100 * 4, 0)));
	tree.scan();
	// A disc image has no tags to write into; the library is where its names can be put right.
	const int64_t one = tree.track_id("Trakc One");
	ASSERT_NE(one, 0);
	EXPECT_TRUE(tree.lib.correct(one, "title", "Track One"));
	tree.scan();
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(one, row));
	EXPECT_EQ(row.title, "Track One");
	EXPECT_EQ(row.subtrack, 0);
	EXPECT_EQ(tree.lib.album_tracks(row.album_id).size(), 2u);
	EXPECT_EQ(tree.lib.album_tracks(row.album_id)[1].title, "Track Two");
	// A title taken from the file's name is a guess, and says so; one the listener gave is not.
	const int64_t late = tree.track_id("Laet");
	ASSERT_NE(late, 0);
	ASSERT_TRUE(tree.lib.track(late, row));
	EXPECT_NE(row.guessed & GuessedTitle, 0);
	EXPECT_NE(row.guessed & GuessedArtist, 0);
	EXPECT_TRUE(tree.lib.correct(late, "title", "Late"));
	tree.scan();
	ASSERT_TRUE(tree.lib.track(late, row));
	EXPECT_EQ(row.title, "Late");
	EXPECT_EQ(row.guessed & GuessedTitle, 0);
	EXPECT_NE(row.guessed & GuessedArtist, 0);                         // the artist is still the folder's word
	EXPECT_EQ(row.artist, "Nina Example");
}

// A picture the listener chose for an album (one looked up, for an album that has none) counts
// before what the album's files and folders have, and stays with the album's tracks.
// A picture inside a file is read in a helper, as everything else of the file's content is: the app
// read it with the whole tag reader in its own process, of any size, from files nobody has looked
// at. A helper that dies on the file leaves the album without its picture, and the app as it was.
TEST(Scanner, APictureInsideAFileIsReadInAHelper) {
	using namespace test_files;
	Tree tree("scan-covers-helper");
	const Bytes inner = {0xFF, 0xD8, 0xFF, 0xE1, 7, 7};
	const auto with_picture = [&](const std::string& album) {
		return flac_with({{4, vorbis_comments({{"TITLE", "One"}, {"ARTIST", "Band"}, {"ALBUM", album}, {"ALBUMARTIST", "Band"}, {"TRACKNUMBER", "1"}})},
		                  {6, flac_picture(3, "image/jpeg", "", inner)}});
	};
	tree.put("Band/Inside/01.flac", with_picture("Inside"));
	tree.put("Band/crash/01.flac", with_picture("Breaks Its Reader"));
	tree.scan();
	const auto album = [&](const std::string& title) {
		for (const AlbumRow& a : tree.lib.albums())
			if (a.title == title) return a;
		return AlbumRow{};
	};
	ASSERT_TRUE(album("Inside").cover_embedded);
	ASSERT_TRUE(album("Breaks Its Reader").cover_embedded);
	Picture picture;
	ASSERT_TRUE(load_cover(album("Inside"), picture, ARIETTA_FAKE_PROBE_PATH));
	EXPECT_EQ(picture.data, inner);
	EXPECT_EQ(picture.mime, "image/jpeg");
	EXPECT_EQ(picture.kind, "Front Cover");
	EXPECT_FALSE(load_cover(album("Breaks Its Reader"), picture, ARIETTA_FAKE_PROBE_PATH)) << "read here, not in the helper that dies on it";
	// A picture file beside the music is read here: its bytes are only looked at by the image reader.
	tree.put("Band/Named/01.flac", song("Two", "Band", "Named", 1));
	tree.put("Band/Named/cover.jpg", inner);
	tree.scan();
	ASSERT_TRUE(load_cover(album("Named"), picture, ARIETTA_FAKE_PROBE_PATH));
	EXPECT_EQ(picture.data, inner);
}

TEST(Corrections, APictureChosenForAnAlbum) {
	Tree tree("corr-picture");
	tree.put("Band/Bare/01.flac", song("One", "Band", "Bare", 1));
	tree.put("Band/Bare/02.flac", song("Two", "Band", "Bare", 2));
	tree.put("Band/Named/01.flac", song("Three", "Band", "Named", 1));
	tree.put("Band/Named/Cover.jpg", Bytes{0xFF, 0xD8, 0xFF, 1, 2, 3});
	tree.scan();
	const auto album = [&](const std::string& title) {
		for (const AlbumRow& a : tree.lib.albums())
			if (a.title == title) return a;
		return AlbumRow{};
	};
	ASSERT_NE(album("Bare").id, 0);
	EXPECT_EQ(album("Bare").cover, "");
	EXPECT_EQ(album("Named").cover, (tree.root / "Band/Named/Cover.jpg").generic_string());
	// Kept by Arietta, outside the music.
	const fs::path kept = test_files::temp_dir() / "corr-picture-kept";
	fs::create_directories(kept);
	const std::string chosen = test_files::write_file("corr-picture-kept/one.jpg", Bytes{0xFF, 0xD8, 0xFF, 9, 9, 9});
	const std::string other = test_files::write_file("corr-picture-kept/two.jpg", Bytes{0xFF, 0xD8, 0xFF, 7, 7, 7});
	EXPECT_FALSE(tree.lib.set_album_picture(987654, chosen));
	EXPECT_EQ(tree.lib.album_picture(album("Bare").id), "");
	EXPECT_TRUE(tree.lib.set_album_picture(album("Bare").id, chosen));
	EXPECT_EQ(tree.lib.album_picture(album("Bare").id), chosen);
	tree.scan();
	EXPECT_EQ(album("Bare").cover, chosen);
	EXPECT_FALSE(album("Bare").cover_embedded);
	// Over a picture the folder has, too; and taken back, the folder's is there again.
	EXPECT_TRUE(tree.lib.set_album_picture(album("Named").id, other));
	tree.scan();
	EXPECT_EQ(album("Named").cover, other);
	EXPECT_TRUE(tree.lib.set_album_picture(album("Named").id, ""));
	tree.scan();
	EXPECT_EQ(album("Named").cover, (tree.root / "Band/Named/Cover.jpg").generic_string());
	// The album under another name is the same tracks: the picture is still theirs.
	EXPECT_TRUE(tree.lib.correct_album(album("Bare").id, "album", "Bare, Renamed"));
	tree.scan();
	EXPECT_EQ(album("Bare").id, 0);
	EXPECT_EQ(album("Bare, Renamed").cover, chosen);
	// It is no name: there is nothing of it to write into the files, and writing the names leaves it.
	NamesOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	const NamesResult written = write_library_names(tree.lib, 0, 0, options);
	EXPECT_EQ(written.written, 2u);
	EXPECT_TRUE(written.kept.empty()) << (written.kept.empty() ? "" : written.kept[0].second);
	tree.scan();
	EXPECT_EQ(album("Bare, Renamed").cover, chosen);
	EXPECT_EQ(tree.lib.album_picture(album("Bare, Renamed").id), chosen);
	EXPECT_EQ(names_plan(tree.lib).written, 0u);
	// The file gone from where Arietta keeps such pictures: the album is as its folder has it (here: without).
	fs::remove(chosen);
	tree.lib.refresh_covers();
	EXPECT_EQ(album("Bare, Renamed").cover, "");
	// "As the files say" is said of the picture as well.
	test_files::write_file("corr-picture-kept/one.jpg", Bytes{0xFF, 0xD8, 0xFF, 9, 9, 9});
	tree.lib.refresh_covers();
	EXPECT_EQ(album("Bare, Renamed").cover, chosen);
	tree.lib.uncorrect_album(album("Bare, Renamed").id);
	tree.scan();
	EXPECT_EQ(album("Bare, Renamed").cover, "");
	EXPECT_EQ(tree.lib.album_picture(album("Bare, Renamed").id), "");
}

// --- Corrections written into the files themselves (names_job.h) ----------------------------------

namespace {

Names hidden_files(const fs::path& under) {
	Names out;
	for (const fs::directory_entry& e : fs::recursive_directory_iterator(under))
		if (e.path().filename().generic_string()[0] == '.') out.push_back(e.path().generic_string());
	return out;
}

Tags file_tags(const fs::path& path) {
	Tags t;
	EXPECT_TRUE(read_tags(path.generic_string(), t));
	return t;
}

std::string why_kept(const NamesResult& r, const std::string& file) {
	for (const auto& [path, why] : r.kept)
		if (path.find(file) != std::string::npos) return why;
	return {};
}

}  // namespace

TEST(Corrections, WrittenIntoTheFilesTheyAreTheFilesOwn) {
	Tree tree("corr-write");
	tree.put("x/01.flac", song("Frist", "Bnad", "Recrod", 1));
	tree.put("x/02.flac", song("Second", "Bnad", "Recrod", 2));
	tree.put("x/03.mp3", test_files::mp3_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"Third"}), test_files::id3_text("TPE1", {"Bnad"}), test_files::id3_text("TPE2", {"Bnad"}),
	                                                                   test_files::id3_text("TALB", {"Recrod"}), test_files::id3_text("TRCK", {"3"}), test_files::id3_text("TDRC", {"1980"})})));
	tree.put("y/01.flac", song("Elsewhere", "Others", "Another", 1));
	// An album in one file, with the sheet that says what its tracks are; and a disc image.
	tree.put("sheet/whole.flac", test_files::flac_verbatim(2, 44100, Bytes(44100 * 4 * 4, 0)));
	const std::string sheet = "PERFORMER \"Sheet Band\"\nTITLE \"Sheet Album\"\nFILE \"whole.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Shete One\"\n    INDEX 01 00:00:00\n"
	                          "  TRACK 02 AUDIO\n    TITLE \"Sheet Two\"\n    INDEX 01 00:02:00\n";
	tree.put("sheet/whole.cue", Bytes(sheet.begin(), sheet.end()));
	sacd_test::ImageSpec stereo;
	stereo.tracks = {{2, 4, "Trakc One"}, {6, 4, "Track Two"}};
	stereo.frames.assign(10, std::vector<uint8_t>(4704 * 2, 0x69));
	stereo.album_title = "On Disc";
	stereo.album_artist = "Disc Artist";
	const sacd_test::Image image = sacd_test::write_image("corr-write.iso", stereo);
	fs::create_directories(tree.root / "discs");
	fs::copy_file(image.path, tree.root / "discs/disc.iso");
	tree.scan();

	const int64_t first = tree.track_id("Frist"), third = tree.track_id("Third"), sheet_one = tree.track_id("Shete One"), disc_one = tree.track_id("Trakc One");
	ASSERT_TRUE(first && third && sheet_one && disc_one);
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(first, row));
	const int64_t album = row.album_id;
	tree.lib.set_rating(first, 8);
	tree.lib.count_play(third);
	EXPECT_TRUE(tree.lib.names_work().empty());                         // nothing is corrected, so there is nothing to write
	EXPECT_TRUE(tree.lib.correct(first, "title", "First"));
	EXPECT_TRUE(tree.lib.correct_album(album, "album", "Record"));
	EXPECT_TRUE(tree.lib.correct_album(album, "albumartist", "The Band"));
	EXPECT_TRUE(tree.lib.correct_album(album, "artist", "The Band; A Guest"));
	EXPECT_TRUE(tree.lib.correct(sheet_one, "title", "Sheet One"));
	EXPECT_TRUE(tree.lib.correct(disc_one, "title", "Track One"));
	tree.scan();
	ASSERT_TRUE(tree.lib.track(first, row));
	const int64_t corrected_album = row.album_id;
	const std::vector<TrackRow> before = tree.lib.album_tracks(corrected_album);
	ASSERT_EQ(before.size(), 3u);
	const auto image_size = fs::file_size(tree.root / "discs/disc.iso");
	const auto image_time = fs::last_write_time(tree.root / "discs/disc.iso");
	const auto whole_time = fs::last_write_time(tree.root / "sheet/whole.flac");

	// What would be done, said before anything is.
	NamesResult plan = names_plan(tree.lib, corrected_album);
	EXPECT_EQ(plan.written, 3u);
	EXPECT_TRUE(plan.kept.empty());
	plan = names_plan(tree.lib);
	EXPECT_EQ(plan.written, 3u);
	EXPECT_EQ(plan.kept.size(), 2u);
	EXPECT_NE(why_kept(plan, "disc.iso").find("disc image"), std::string::npos);
	EXPECT_NE(why_kept(plan, "whole.flac").find("several tracks"), std::string::npos);
	EXPECT_EQ(file_tags(tree.root / "x/01.flac").title, "Frist");       // and nothing was

	// One album.
	NamesOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	size_t reports = 0, last_done = 0;
	options.progress = [&](const NamesProgress& p) {
		++reports;
		last_done = p.done;
		EXPECT_EQ(p.files, 3u);
	};
	NamesResult r = write_library_names(tree.lib, corrected_album, 0, options);
	EXPECT_TRUE(r.isolated);
	EXPECT_EQ(r.written, 3u);
	EXPECT_EQ(r.already, 0u);
	EXPECT_TRUE(r.kept.empty());
	EXPECT_FALSE(r.cancelled);
	EXPECT_EQ(last_done, 3u);
	EXPECT_GE(reports, 4u);
	EXPECT_TRUE(hidden_files(tree.root).empty());
	// The files say it themselves now ...
	Tags t = file_tags(tree.root / "x/01.flac");
	EXPECT_EQ(t.title, "First");
	EXPECT_EQ(t.album, "Record");
	EXPECT_EQ(t.album_artists, (Names{"The Band"}));
	EXPECT_EQ(t.artists, (Names{"The Band", "A Guest"}));
	EXPECT_EQ(t.date, "1980");
	t = file_tags(tree.root / "x/03.mp3");
	EXPECT_EQ(t.title, "Third");
	EXPECT_EQ(t.album, "Record");
	EXPECT_EQ(t.artists, (Names{"The Band", "A Guest"}));
	// ... so the library need not say it over them: the corrections are gone, and after the scan all is as it was shown before.
	EXPECT_TRUE(tree.lib.corrections(first).empty());
	EXPECT_TRUE(tree.lib.corrections(third).empty());
	EXPECT_EQ(tree.lib.corrected_in_album(corrected_album), 0);
	ScanResult scanned = tree.scan();
	EXPECT_EQ(scanned.changed, 3u);
	const std::vector<TrackRow> after = tree.lib.album_tracks(corrected_album);
	ASSERT_EQ(after.size(), 3u);
	for (size_t i = 0; i < 3; ++i) {
		EXPECT_EQ(after[i].id, before[i].id);
		EXPECT_EQ(after[i].title, before[i].title);
		EXPECT_EQ(after[i].artist, before[i].artist);
		EXPECT_EQ(after[i].album, before[i].album);
		EXPECT_EQ(after[i].album_artist, before[i].album_artist);
		EXPECT_EQ(after[i].track, before[i].track);
		EXPECT_EQ(after[i].date, before[i].date);
	}
	ASSERT_TRUE(tree.lib.track(first, row));
	EXPECT_EQ(row.title, "First");
	EXPECT_EQ(row.rating, 8);
	ASSERT_TRUE(tree.lib.track(third, row));
	EXPECT_EQ(row.play_count, 1);
	EXPECT_EQ(tree.lib.albums().size(), 4u);
	EXPECT_EQ(tree.scan().changed, 0u);
	EXPECT_EQ(names_plan(tree.lib, corrected_album).written, 0u);

	// Everything else: a disc image and a file of several tracks are not written to, and keep their corrections.
	options.progress = {};
	r = write_library_names(tree.lib, 0, 0, options);
	EXPECT_EQ(r.written, 0u);
	EXPECT_EQ(r.kept.size(), 2u);
	EXPECT_NE(why_kept(r, "disc.iso").find("disc image"), std::string::npos);
	EXPECT_NE(why_kept(r, "whole.flac").find("several tracks"), std::string::npos);
	EXPECT_EQ(fs::file_size(tree.root / "discs/disc.iso"), image_size);
	EXPECT_EQ(fs::last_write_time(tree.root / "discs/disc.iso"), image_time);
	EXPECT_EQ(fs::last_write_time(tree.root / "sheet/whole.flac"), whole_time);
	EXPECT_EQ(tree.lib.corrections(sheet_one).size(), 1u);
	EXPECT_EQ(tree.lib.corrections(disc_one).size(), 1u);
	tree.scan();
	ASSERT_TRUE(tree.lib.track(disc_one, row));
	EXPECT_EQ(row.title, "Track One");
	ASSERT_TRUE(tree.lib.track(sheet_one, row));
	EXPECT_EQ(row.title, "Sheet One");
	EXPECT_TRUE(hidden_files(tree.root).empty());
}

// What goes wrong with one file is that file's matter: it is as it was, it keeps its correction,
// and the others are written.
TEST(Corrections, AFileThatCannotBeWrittenKeepsItsCorrection) {
	Tree tree("corr-write-fails");
	tree.put("a/01.flac", song("One", "Bnad", "Record", 1));
	tree.put("a/02 crash.flac", song("Two", "Bnad", "Record", 2));
	tree.put("a/03 nonsense.flac", song("Three", "Bnad", "Record", 3));
	tree.put("a/04 hang.flac", song("Four", "Bnad", "Record", 4));
	tree.put("a/05.flac", song("Five", "Bnad", "Record", 5));
	tree.put("a/06.flac", song("Six", "Bnad", "Record", 6));
	tree.scan();
	const Bytes two = song("Two", "Bnad", "Record", 2), three = song("Three", "Bnad", "Record", 3), four = song("Four", "Bnad", "Record", 4);
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(tree.track_id("One"), row));
	EXPECT_TRUE(tree.lib.correct_album(row.album_id, "artist", "Band"));
	tree.scan();
	// A second name on the disk for the fifth; the sixth is protected.
	fs::create_hard_link(tree.root / "a/05.flac", tree.root / "twin.bin");
	fs::permissions(tree.root / "a/06.flac", fs::perms::owner_read);

	// With a helper that dies on one file before it began, answers nonsense about another after
	// making its copy, and never comes back from a third.
	NamesOptions options;
	options.helper = ARIETTA_FAKE_PROBE_PATH;
	options.seconds_per_file = 1.0;
	const NamesResult r = write_library_names(tree.lib, 0, 0, options);
	EXPECT_EQ(r.written, 1u);
	EXPECT_EQ(r.kept.size(), test_system::above_protection() ? 4u : 5u);
	EXPECT_NE(why_kept(r, "02 crash").find("broke off"), std::string::npos) << why_kept(r, "02 crash");
	EXPECT_NE(why_kept(r, "03 nonsense").find("broke off"), std::string::npos) << why_kept(r, "03 nonsense");
	EXPECT_NE(why_kept(r, "04 hang").find("too long"), std::string::npos) << why_kept(r, "04 hang");
	EXPECT_NE(why_kept(r, "05.flac").find("second name"), std::string::npos) << why_kept(r, "05.flac");
	if (!test_system::above_protection()) EXPECT_NE(why_kept(r, "06.flac").find("protected"), std::string::npos) << why_kept(r, "06.flac");
	fs::permissions(tree.root / "a/06.flac", fs::perms::owner_read | fs::perms::owner_write);
	EXPECT_TRUE(hidden_files(tree.root).empty());                       // no copy is left of any of them
	const auto bytes = [&](const char* name) {
		std::ifstream in(tree.root / name, std::ios::binary);
		return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	EXPECT_EQ(bytes("a/02 crash.flac"), two);
	EXPECT_EQ(bytes("a/03 nonsense.flac"), three);
	EXPECT_EQ(bytes("a/04 hang.flac"), four);
	EXPECT_EQ(file_tags(tree.root / "a/01.flac").artists, (Names{"Band"}));
	EXPECT_TRUE(tree.lib.corrections(tree.track_id("One")).empty());
	EXPECT_EQ(tree.lib.corrections(tree.track_id("Two")).size(), 1u);
	EXPECT_EQ(tree.lib.corrections(tree.track_id("Five")).size(), 1u);
	tree.scan();
	// Shown as before either way: one album, by the name the listener gave.
	const std::vector<AlbumRow> albums = tree.lib.albums();
	ASSERT_EQ(albums.size(), 1u);
	for (const TrackRow& t : tree.lib.album_tracks(albums[0].id)) EXPECT_EQ(t.artist, "Band") << t.title;

	// Stopped before it began: nothing at all is done.
	options.helper = ARIETTA_PROBE_PATH;
	options.cancelled = [] { return true; };
	const NamesResult stopped = write_library_names(tree.lib, 0, 0, options);
	EXPECT_TRUE(stopped.cancelled);
	EXPECT_EQ(stopped.written, 0u);
	EXPECT_EQ(bytes("a/02 crash.flac"), two);
	EXPECT_TRUE(hidden_files(tree.root).empty());

	// Without helper processes the work is done here, the same way.
	options.cancelled = {};
	options.helper = "/nonexistent/arietta-probe";
	fs::remove(tree.root / "twin.bin");
	const NamesResult here = write_library_names(tree.lib, 0, 0, options);
	EXPECT_FALSE(here.isolated);
	EXPECT_EQ(here.written, 5u);
	EXPECT_TRUE(here.kept.empty()) << (here.kept.empty() ? "" : here.kept[0].second);
	EXPECT_EQ(file_tags(tree.root / "a/04 hang.flac").artists, (Names{"Band"}));
	EXPECT_TRUE(hidden_files(tree.root).empty());
}

// A file that could be read before and cannot for once (a drive that stumbles, a reader that
// took too long, a file caught half written) used to lose its tracks, and with them the
// ratings, the counts and now the corrections.
TEST(Scanner, AFileThatCannotBeReadForOnceKeepsWhatIsKnownOfIt) {
	Tree tree("scan-for-once");
	const Bytes good = song("Kept", "Band", "Record", 1);
	tree.put("Band/Record/01.flac", good);
	tree.put("Band/Record/02.flac", song("Other", "Band", "Record", 2));
	tree.scan();
	const int64_t kept = tree.track_id("Kept");
	ASSERT_NE(kept, 0);
	tree.lib.set_rating(kept, 9);
	EXPECT_TRUE(tree.lib.correct(kept, "title", "Kept Well"));
	tree.scan();
	tree.put("Band/Record/01.flac", Bytes(3000, 0x55));
	ScanResult r = tree.scan();
	EXPECT_EQ(r.unreadable.size(), 1u);
	EXPECT_EQ(tree.track_titles(), (Names{"Other"}));                  // out of sight ...
	EXPECT_EQ(tree.lib.unreadable_files().size(), 1u);
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(kept, row));                            // ... and not forgotten
	EXPECT_FALSE(row.present);
	EXPECT_EQ(row.rating, 9);
	tree.put("Band/Record/01.flac", good);
	tree.scan();
	EXPECT_EQ(tree.track_titles(), (Names{"Kept Well", "Other"}));
	ASSERT_TRUE(tree.lib.track(kept, row));
	EXPECT_TRUE(row.present);
	EXPECT_EQ(row.rating, 9);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
}

// An album under another name is the same arrival: where albums are shown newest first, one
// that was put right does not jump to the front.
TEST(Corrections, AnAlbumPutRightIsAsOldInTheLibraryAsItWas) {
	const fs::path root = test_files::temp_dir() / "corr-added";
	fs::remove_all(root);
	fs::create_directories(root / "music/x");
	const std::string file = (root / "library.db").generic_string();
	const auto put = [&](const std::string& name, const Bytes& data) {
		std::FILE* f = std::fopen((root / "music/x" / name).generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
	};
	put("01.flac", song("One", "Band", "Recrod", 1));
	put("02.flac", song("Two", "Band", "Recrod", 2));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	int64_t album = 0;
	{
		Library lib(file);
		lib.add_root((root / "music").generic_string());
		scan(lib, options);
		ASSERT_EQ(lib.albums().size(), 1u);
		album = lib.albums()[0].id;
	}
	{
		Db db(file);
		db.exec("UPDATE albums SET added = 1000000");              // long ago
	}
	Library lib(file);
	EXPECT_TRUE(lib.correct_album(album, "album", "Record"));
	scan(lib, options);
	ASSERT_EQ(lib.albums().size(), 1u);
	EXPECT_EQ(lib.albums()[0].title, "Record");
	EXPECT_NE(lib.albums()[0].id, album);
	EXPECT_EQ(lib.albums()[0].added, 1000000);
}

// What a file's signature looks at: its size and the music between its first and last 64 KiB, where tags are
// kept; a small file whole; a FLAC file's own MD5 of its samples.
TEST(FileSignature, WhatItLooksAt) {
	Bytes big(600 * 1024);
	for (size_t i = 0; i < big.size(); ++i) big[i] = (uint8_t)(i * 7 + i / 300);
	// A WAV with a chunk of something else on either side of its music.
	const auto chunk = [&](size_t at, const char* name, size_t bytes) {
		std::copy_n(name, 4, big.begin() + (ptrdiff_t)at);
		for (int i = 0; i < 4; ++i) big[at + 4 + (size_t)i] = (uint8_t)(bytes >> (8 * i));
	};
	const size_t music_at = 1000, music_bytes = big.size() - 1000 - 1000;
	chunk(0, "RIFF", big.size() - 8);
	std::copy_n("WAVE", 4, big.begin() + 8);
	chunk(12, "LIST", music_at - 8 - 20);
	chunk(music_at - 8, "data", music_bytes);
	chunk(music_at + music_bytes, "LIST", 992);
	const auto sign = [](const Bytes& bytes, int kind = kSignatureKind) { return sign_file(test_files::write_file("signature.bin", bytes), kind); };
	for (const int kind : {1, 2, 3, 4}) {
		SCOPED_TRACE(kind);
		const std::string first = sign(big, kind).text;
		ASSERT_EQ(first.rfind("s" + std::to_string(kind) + ":", 0), 0u);
		EXPECT_EQ(signature_kind(first), kind);
		EXPECT_EQ(first.size(), 35u);
		EXPECT_EQ(sign(big, kind).strong, kind == 1 || kind == 4);      // (the others looked at too little to be sure of anything)
		Bytes other = big;
		other[100] ^= 1;                                  // a tag at the beginning, changed in its room
		other[big.size() - 100] ^= 1;                     // and one at the end
		EXPECT_EQ(sign(other, kind).text, first);
		other = big;
		other[kind == 1 ? 64 * 1024 + 2 : kind == 4 ? music_at + 2 : big.size() / 2 + 100] ^= 1;     // the music
		EXPECT_NE(sign(other, kind).text, first);
		other = big;
		other.push_back(0);
		EXPECT_NE(sign(other, kind).text, first);
		Bytes small(1000, 7);
		const std::string tiny = sign(small, kind).text;
		small[0] = 8;
		EXPECT_NE(sign(small, kind).text, tiny);
	}
	// Silence is the same in every recording: it may tell two apart, never that they are one.
	Bytes quiet(600 * 1024, 0);
	std::copy_n(big.begin() + 300 * 1024, 40 * 1024, quiet.begin() + 300 * 1024);
	EXPECT_FALSE(sign(quiet).strong);
	EXPECT_FALSE(sign(quiet, 1).strong);
	EXPECT_EQ(file_signature((test_files::temp_dir() / "not-there.bin").generic_string()), "");

	// FLAC: what its head says of the music, whatever lies between (its tags, its pictures, how it is packed).
	Bytes flac = big;
	const auto head = [](Bytes& f, size_t at, int largest, uint8_t md5) {
		const uint8_t begin[8] = {'f', 'L', 'a', 'C', 0, 0, 0, 34};
		std::copy_n(begin, 8, f.begin() + (ptrdiff_t)at);
		for (int i = 0; i < 34; ++i) f[at + 8 + (size_t)i] = i < 18 ? 16 : md5;
		f[at + 8 + 7] = 0;
		f[at + 8 + 8] = (uint8_t)(largest >> 8);
		f[at + 8 + 9] = (uint8_t)largest;
	};
	head(flac, 0, 9000, 5);
	const FileSignature music = sign(flac);
	EXPECT_TRUE(music.strong);
	Bytes other = flac;
	for (size_t i = 100; i < other.size(); ++i) other[i] ^= 0x33;
	EXPECT_EQ(sign(other).text, music.text);
	head(other, 0, 9000, 6);
	EXPECT_NE(sign(other).text, music.text);
	head(other, 0, 14, 5);                                // frames of a dozen bytes: silence
	EXPECT_FALSE(sign(other).strong);
	head(flac, 0, 9000, 0);                               // no MD5: its bytes, at three places
	flac[4] = 0x80;                                       // (and the music right behind)
	other = flac;
	other[other.size() / 2] ^= 1;
	EXPECT_TRUE(sign(flac).strong);
	EXPECT_NE(sign(flac).text, sign(other).text);
	// Behind an ID3 tag, which some put in front of one.
	Bytes tagged = big;
	const uint8_t id3[10] = {'I', 'D', '3', 3, 0, 0, 0, 6, 0, 0};          // 6 * 128 * 128 bytes
	std::copy_n(id3, 10, tagged.begin());
	head(tagged, 10 + 6 * 128 * 128, 9000, 5);
	const FileSignature behind = sign(tagged);
	tagged[300 * 1024] ^= 1;
	EXPECT_EQ(sign(tagged).text, behind.text);
	head(tagged, 10 + 6 * 128 * 128, 9000, 6);
	EXPECT_NE(sign(tagged).text, behind.text);
}

// Any two files of one size that share what they like (silence, an intro, a middle, an ending) and differ in
// one stretch: a signature tells them apart, or says that it is not sure. Made up at random, for each kind.
TEST(FileSignature, FilesThatShareStretchesAreNotOne) {
	std::mt19937 r(20261223);
	const auto n = [&](size_t lo, size_t hi) { return lo + r() % (hi - lo + 1); };
	const auto noise = [&](Bytes& b, size_t from, size_t to) {
		for (size_t i = from; i + 4 <= to; i += 4) {
			const uint32_t v = r();
			std::memcpy(b.data() + i, &v, 4);
		}
	};
	const auto sign = [](const Bytes& bytes, int kind) { return sign_file(test_files::write_file("signature-pair.bin", bytes), kind); };
	int sure = 0, pairs = 0;
	for (int round = 0; round < 150; ++round) {
		Bytes one(n(200, 2500) * 1024);
		noise(one, 0, one.size());
		const bool packed = n(0, 2) == 0;                  // as a compressed file begins, or as a WAV does
		const uint8_t mpeg[4] = {0xff, 0xfb, 0x90, 0x44};
		const auto head = [&](Bytes& b) {
			if (packed) std::copy_n(mpeg, 4, b.begin());
			else {
				const Bytes wav = test_files::wav(2, 44100, 16, Bytes(b.size() - 44, 0));
				std::copy_n(wav.begin(), 44, b.begin());
			}
		};
		for (size_t k = n(0, 3); k > 0; --k) {
			const size_t from = n(4, one.size() - 1), to = std::min(one.size(), from + n(1, one.size() / 2));
			std::fill(one.begin() + (ptrdiff_t)from, one.begin() + (ptrdiff_t)to, 0);
		}
		head(one);
		// Where they differ: a tenth of what lies between the ends (three tenths of a compressed file).
		const size_t inside = one.size() - 128 * 1024, stretch = inside * (packed ? 3 : 1) / 10 + 8192, from = 64 * 1024 + n(0, inside - std::min(inside, stretch));
		Bytes two = one;
		noise(two, from, std::min(two.size(), from + stretch));
		for (const int kind : {1, 2, 3, 4}) {
			const FileSignature a = sign(one, kind), b = sign(two, kind);
			if (kind == 1 && packed) continue;             // (the same places whatever the file)
			++pairs;
			sure += a.strong;
			EXPECT_FALSE(a.text == b.text && (a.strong || b.strong)) << "kind " << kind << ", round " << round << ", " << one.size() << " bytes, other from " << from << " for " << stretch;
		}
	}
	EXPECT_GT(sure * 3, pairs);                            // (and it is not always unsure)
}

// A picture that is most of a file is the same in every track of an album: it says nothing of the music.
TEST(FileSignature, APictureIsNotTheMusic) {
	std::mt19937 r(5);
	const auto noise = [&](size_t bytes) {
		Bytes b(bytes);
		for (uint8_t& x : b) x = (uint8_t)r();
		return b;
	};
	const auto join = [](std::initializer_list<Bytes> parts) {
		Bytes all;
		for (const Bytes& p : parts) all.insert(all.end(), p.begin(), p.end());
		return all;
	};
	const auto big = [](size_t n) { return Bytes{(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}; };
	const auto text = [](const char* t) { return Bytes(t, t + std::strlen(t)); };
	const Bytes picture = noise(1'500'000);
	const Bytes ftyp = join({big(24), text("ftypM4A "), Bytes(12, 0)});
	const auto m4a = [&](const Bytes& music, bool front) {
		const Bytes moov = join({big(picture.size() + 8), text("moov"), picture}), mdat = join({big(music.size() + 8), text("mdat"), music});
		return front ? join({ftyp, moov, mdat}) : join({ftyp, mdat, moov});
	};
	const auto flac = [&](const Bytes& music) {        // without the MD5
		Bytes info(34, 0);
		info[8] = 0x30;
		const size_t n = picture.size();
		return join({text("fLaC"), {0, 0, 0, 34}, info, {0x86, (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}, picture, music});
	};
	const auto mp3 = [&](const Bytes& music, bool front) {
		const size_t n = picture.size();
		Bytes id3 = join({text("ID3"), {3, 0, 0, (uint8_t)(n >> 21 & 0x7f), (uint8_t)(n >> 14 & 0x7f), (uint8_t)(n >> 7 & 0x7f), (uint8_t)(n & 0x7f)}, picture});
		Bytes ape = join({picture, text("APETAGEX"), {0xd0, 7, 0, 0}});
		const size_t tag = n + 32;
		for (int i = 0; i < 4; ++i) ape.push_back((uint8_t)(tag >> (8 * i)));
		ape.resize(ape.size() + 16, 0);
		const Bytes audio = join({{0xff, 0xfb, 0x90, 0x44}, music});
		return front ? join({id3, audio}) : join({audio, ape});
	};
	const auto wav = [&](const Bytes& music) {
		const Bytes w = test_files::wav(2, 44100, 16, music);
		return join({w, text("id3 "), {(uint8_t)picture.size(), (uint8_t)(picture.size() >> 8), (uint8_t)(picture.size() >> 16), 0}, picture});
	};
	const Bytes one = noise(120'000), two = noise(120'000);
	const auto ogg = [&](const Bytes& music) { return join({text("OggS"), picture, music}); };
	const std::vector<std::pair<const char*, std::function<Bytes(const Bytes&)>>> kinds = {
		{"m4a, picture first", [&](const Bytes& m) { return m4a(m, true); }}, {"m4a, picture last", [&](const Bytes& m) { return m4a(m, false); }}, {"flac", flac},
		{"mp3, id3", [&](const Bytes& m) { return mp3(m, true); }}, {"mp3, ape", [&](const Bytes& m) { return mp3(m, false); }}, {"wav", wav}, {"ogg", ogg}};
	for (const auto& [name, make] : kinds)
		for (const int kind : {1, 4}) {
			SCOPED_TRACE(std::string(name) + ", kind " + std::to_string(kind));
			const FileSignature a = sign_file(test_files::write_file("signature-picture.bin", make(one)), kind), b = sign_file(test_files::write_file("signature-picture.bin", make(two)), kind);
			EXPECT_FALSE(a.text == b.text && (a.strong || b.strong));
			if (kind == 4 && std::string(name) != "ogg") {
				EXPECT_TRUE(a.strong);
				EXPECT_NE(a.text, b.text);
			}
		}
}

// An untagged recording gone, and one of the same name, size and time there that differs between the places looked at and
// has tags: its tags say what it is.
TEST(Scanner, ANewFilesTagsAreReadBeforeItIsTakenForAnUntaggedOne) {
	Bytes samples(900'000, 0);
	const Bytes one = test_files::wav(1, 44100, 16, samples);
	std::mt19937 noise(8);
	for (size_t i = 80'000; i < 98'000; ++i) samples[i] = (uint8_t)noise();
	for (const bool tagged : {false, true}) {
		SCOPED_TRACE(tagged);
		Tree tree("scan-new-tags");
		tree.put("A/01.wav", one);
		tree.scan();
		const int64_t old = tree.track_id("01");
		tree.lib.set_rating(old, 9);
		const auto when = fs::last_write_time(tree.root / "A/01.wav");
		fs::remove_all(tree.root / "A");
		Bytes two = one;
		if (tagged) {
			// A LIST INFO with a title, in the room of the last samples: the same size.
			two = test_files::wav(1, 44100, 16, Bytes(samples.begin(), samples.end() - 32));
			const char info[] = "LIST\x18\0\0\0INFOINAM\x0c\0\0\0Another one\0";
			two.insert(two.end(), info, info + 32);
			const uint32_t riff = (uint32_t)two.size() - 8;
			for (int i = 0; i < 4; ++i) two[4 + (size_t)i] = (uint8_t)(riff >> (8 * i));
			ASSERT_EQ(two.size(), one.size());
		}
		tree.put("B/01.wav", two);
		fs::last_write_time(tree.root / "B/01.wav", when);
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, tagged ? 0u : 1u);
		TrackRow t;
		ASSERT_TRUE(tree.lib.track(old, t));
		EXPECT_EQ(t.present, !tagged);
		if (tagged) EXPECT_NE(tree.track_id("Another one"), 0);
	}
}

// A folder of untagged recordings renamed: the same bytes, so the same tracks, with what the
// listener put right. Moved without being read.
TEST(Scanner, AnUntaggedFolderRenamedKeepsItsTracks) {
	Tree tree("scan-untagged-rename");
	tree.put("A/01 - Original.wav", recording(1));
	tree.scan();
	const int64_t old = tree.track_id("Original");
	ASSERT_NE(old, 0);
	tree.lib.correct(old, "title", "Edited");
	tree.lib.set_rating(old, 8);
	tree.scan();
	fs::rename(tree.root / "A", tree.root / "B");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added + r.missing + r.changed, 0u);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(old, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.title, "Edited");
	EXPECT_EQ(t.rating, 8);
	EXPECT_EQ(tree.track_titles(), Names{"Edited"});
	EXPECT_EQ(tree.scan().unchanged, 1u);
}

// The same in a library whose signatures are of the first kind (until 2026-12-23), and beside one
// of today's.
TEST(Scanner, AFolderRenamedIsFoundByAnOlderSignature) {
	const fs::path dir = test_files::temp_dir() / "scan-older-signature";
	fs::remove_all(dir);
	fs::create_directories(dir / "music/A");
	const auto put = [&](const std::string& name, const Bytes& data) {
		std::ofstream out(dir / "music/A" / name, std::ios::binary);
		out.write((const char*)data.data(), (std::streamsize)data.size());
	};
	put("01 - Original.wav", recording(1));
	put("02 - Other.wav", recording(2));
	const std::string file = (dir / "library.db").generic_string();
	Library lib(file);
	lib.add_root((dir / "music").generic_string());
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	ASSERT_EQ(scan(lib, options).added, 2u);
	const auto id_of = [&](const char* title) {
		for (const TrackRow& t : lib.search(title).tracks) return t.id;
		return (int64_t)0;
	};
	const int64_t old = id_of("Original"), other = id_of("Other");
	ASSERT_NE(old, 0);
	ASSERT_NE(other, 0);
	EXPECT_EQ(signature_kind(lib.signature_of(old)), kSignatureKind);
	Db(file).prepare("UPDATE files SET signature = ? WHERE name = '01 - Original.wav'").bind(1, file_signature((dir / "music/A/01 - Original.wav").generic_string(), 1)).run();
	EXPECT_EQ(signature_kind(lib.signature_of(old)), 1);
	lib.set_rating(old, 8);
	lib.set_rating(other, 6);
	fs::rename(dir / "music/A", dir / "music/B");
	const ScanResult r = scan(lib, options);
	EXPECT_EQ(r.moved, 2u);
	EXPECT_EQ(r.added + r.missing + r.changed, 0u);
	TrackRow t;
	ASSERT_TRUE(lib.track(old, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.rating, 8);
	ASSERT_TRUE(lib.track(other, t));
	EXPECT_EQ(t.rating, 6);
}

// Another recording of the same length, size, time and name, without tags, where one went away: two
// tracks, what was put right staying with the one it was put right for.
TEST(Scanner, AnotherRecordingOfTheSameSizeTimeAndNameIsNoMove) {
	for (const std::string path : {"B/01 - Original.wav", "A/02 - Other.wav"}) {
		SCOPED_TRACE(path);
		Tree tree("scan-untagged-other");
		const Bytes one = recording(1), two = recording(2);
		ASSERT_EQ(one.size(), two.size());
		tree.put("A/01 - Original.wav", one);
		tree.scan();
		const int64_t old = tree.track_id("Original");
		ASSERT_NE(old, 0);
		tree.lib.correct(old, "title", "Edited");
		tree.scan();
		const auto when = fs::last_write_time(tree.root / "A/01 - Original.wav");
		fs::remove(tree.root / "A/01 - Original.wav");
		tree.put(path, two);
		fs::last_write_time(tree.root / path, when);
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 0u);
		EXPECT_EQ(r.added, 1u);
		EXPECT_EQ(r.missing, 1u);
		TrackRow t;
		ASSERT_TRUE(tree.lib.track(old, t));
		EXPECT_FALSE(t.present);
		EXPECT_EQ(t.title, "Edited");
		const Names titles = tree.track_titles();
		ASSERT_EQ(titles.size(), 1u);
		EXPECT_NE(titles.front(), "Edited");
	}
}

// Two recordings alike in the middle and in size and time only: not one that moved.
TEST(Scanner, TheSameMiddleAloneIsNoMove) {
	Tree tree("scan-same-middle");
	Bytes samples(900'000);
	std::mt19937 noise(1);
	for (uint8_t& b : samples) b = (uint8_t)noise();
	const Bytes one = test_files::wav(1, 44100, 16, samples);
	Bytes two = one;
	for (size_t i = 44; i < two.size(); ++i)
		if (i < 400'000 || i >= 500'000) two[i] ^= 0x15;
	tree.put("A/01 - Original.wav", one);
	tree.scan();
	const int64_t old = tree.track_id("Original");
	ASSERT_NE(old, 0);
	tree.lib.set_rating(old, 9);
	const auto when = fs::last_write_time(tree.root / "A/01 - Original.wav");
	fs::remove(tree.root / "A/01 - Original.wav");
	tree.put("B/07 - Different.wav", two);
	fs::last_write_time(tree.root / "B/07 - Different.wav", when);
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 0u);
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(r.missing, 1u);
	EXPECT_NE(tree.track_id("Different"), old);
}

// The same, sharing more: a silent beginning or the same intro, and the middle, in a library whose signature of
// the first is of any kind there was. What the listener said of the one stays with it. And the file
// itself, moved, is found by every kind: by those that looked at a passage or two under its own name only.
TEST(Scanner, WhatTwoRecordingsShareMakesThemNoneTheMoreOne) {
	for (const bool intro : {false, true}) {
		for (const int kind : {1, 2, 3, 4}) {
			SCOPED_TRACE(std::string(intro ? "a shared intro" : "a silent beginning") + ", kind " + std::to_string(kind));
			Bytes samples(900'000);
			std::mt19937 noise(3);
			for (uint8_t& b : samples) b = (uint8_t)noise();
			if (!intro) std::fill_n(samples.begin(), 150'000, 0);
			const Bytes one = test_files::wav(1, 44100, 16, samples);
			Bytes two = one;
			for (size_t i = 44 + 150'000; i < two.size(); ++i)
				if (i < 400'000 || i >= 500'000) two[i] ^= 0x15;
			for (const bool itself : {false, true}) {
				SCOPED_TRACE(itself);
				const fs::path file = test_files::temp_dir() / "scan-shared.db";
				for (const char* end : {"", "-wal", "-shm"}) fs::remove(file.generic_string() + end);
				Tree tree("scan-shared", file.generic_string());
				tree.put("A/01 - Original.wav", one);
				tree.scan();
				const int64_t old = tree.track_id("Original");
				ASSERT_NE(old, 0);
				tree.lib.set_rating(old, 9);
				tree.sign_as("01 - Original.wav", file_signature((tree.root / "A/01 - Original.wav").generic_string(), kind));
				const auto when = fs::last_write_time(tree.root / "A/01 - Original.wav");
				fs::remove_all(tree.root / "A");
				const std::string there = itself ? "B/01 - Original.wav" : "B/07 - Different.wav";
				tree.put(there, itself ? one : two);
				fs::last_write_time(tree.root / there, when);
				const ScanResult r = tree.scan();
				EXPECT_EQ(r.moved, itself ? 1u : 0u);
				EXPECT_EQ(r.added, itself ? 0u : 1u);
				TrackRow t;
				ASSERT_TRUE(tree.lib.track(old, t));
				EXPECT_EQ(t.present, itself);
				EXPECT_EQ(t.rating, 9);
				if (!itself) EXPECT_NE(tree.track_id("Different"), old);
			}
		}
	}
}

// A file copied to another folder without its time (a copy that does not keep times) is the same
// bytes under the same name: moved, and read, since it may have been written to. Copied and
// renamed at once without tags, nothing says it is the same: a new track.
TEST(Scanner, AFileCopiedWithoutItsTime) {
	Tree tree("scan-copied");
	tree.put("A/01 - One.wav", recording(1));
	tree.put("A/02 - Two.wav", recording(2));
	tree.scan();
	const int64_t one = tree.track_id("One"), two = tree.track_id("Two");
	ASSERT_NE(one, 0);
	ASSERT_NE(two, 0);
	tree.lib.set_rating(one, 6);
	tree.lib.set_rating(two, 4);
	fs::remove_all(tree.root / "A");
	tree.put("B/01 - One.wav", recording(1));
	tree.put("B/Second.wav", recording(2));
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(r.missing, 1u);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(one, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.rating, 6);
	ASSERT_TRUE(tree.lib.track(two, t));
	EXPECT_FALSE(t.present);
	EXPECT_EQ(tree.scan().unchanged, 2u);
}

// What a file says of its music is all the library knows of a recording: another recording with
// the same title, artist, album, number and length to the second, where one went away, is taken for
// it (a rip replaced by a better one keeps its rating and its places in playlists).
TEST(Scanner, TheSameTagsAndLengthAreTakenForTheSameSong) {
	Tree tree("scan-same-tags");
	const test_files::Fields tags = {{"INAM", "Song"}, {"IART", "Band"}, {"IPRD", "Album"}};
	tree.put("A/01.wav", recording(1, tags));
	tree.scan();
	const int64_t old = tree.track_id("Song");
	ASSERT_NE(old, 0);
	tree.lib.set_rating(old, 9);
	fs::remove_all(tree.root / "A");
	tree.put("B/01.wav", recording(2, tags));
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.added + r.missing, 0u);
	TrackRow t;
	ASSERT_TRUE(tree.lib.track(old, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.rating, 9);
}

// A library from before there were signatures: untagged files are found again by size, time and the
// same name or folder, but only where the new file says nothing of its music either; tagged ones by
// what they say. Two different files of one size and time are still no move.
TEST(Scanner, FilesReadBeforeThereWereSignatures) {
	const fs::path dir = test_files::temp_dir() / "scan-legacy";
	fs::remove_all(dir);
	fs::create_directories(dir / "music");
	const std::string db = (dir / "library.db").generic_string();
	const auto write = [&](const std::string& inside, const Bytes& data, fs::file_time_type when) {
		const fs::path path = dir / "music" / inside;
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
		fs::last_write_time(path, when);
	};
	const auto when = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
	const Bytes first = song("One", "Band", "Album", 1), other = song("Two", "Duo!", "Other", 2);
	ASSERT_EQ(first.size(), other.size());
	write("A/01 - Untagged.wav", recording(1), when);
	write("b/01.flac", first, when + std::chrono::seconds(10));
	write("c/03.flac", song("Three", "Band", "Album", 3), when + std::chrono::seconds(20));
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	int64_t untagged = 0, tagged = 0, three = 0;
	{
		Library lib(db);
		lib.add_root((dir / "music").generic_string());
		scan(lib, options);
		for (const TrackRow& t : lib.search("Untagged").tracks) untagged = t.id;
		for (const TrackRow& t : lib.search("One").tracks) tagged = t.id;
		for (const TrackRow& t : lib.search("Three").tracks) three = t.id;
		ASSERT_NE(untagged, 0);
		ASSERT_NE(tagged, 0);
		ASSERT_NE(three, 0);
		lib.correct(untagged, "title", "Edited");
		lib.correct(tagged, "title", "Also edited");
		lib.set_rating(three, 7);
		scan(lib, options);
	}
	{
		Db raw(db);
		raw.exec("UPDATE files SET signature = NULL");
	}
	fs::rename(dir / "music/A", dir / "music/D");
	fs::remove(dir / "music/b/01.flac");
	write("e/01.flac", other, when + std::chrono::seconds(10));
	fs::rename(dir / "music/c", dir / "music/f");
	Library lib(db);
	const ScanResult r = scan(lib, options);
	EXPECT_EQ(r.moved, 2u);
	EXPECT_EQ(r.added, 1u);
	EXPECT_EQ(r.missing, 1u);
	TrackRow t;
	ASSERT_TRUE(lib.track(untagged, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.title, "Edited");
	ASSERT_TRUE(lib.track(three, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.rating, 7);
	ASSERT_TRUE(lib.track(tagged, t));
	EXPECT_FALSE(t.present);
	EXPECT_EQ(t.title, "Also edited");
	// Read now, they have signatures: the next move goes by those.
	EXPECT_EQ(scan(lib, options).unchanged, 3u);
	fs::rename(dir / "music/D", dir / "music/G");
	EXPECT_EQ(scan(lib, options).moved, 1u);
	ASSERT_TRUE(lib.track(untagged, t));
	EXPECT_TRUE(t.present);
}

// A library folder found again elsewhere (a drive mounted at another place, a collection copied to a
// new disk): looked at first, with nothing changed; then moved with everything known of its tracks,
// the full paths a playlist's entries and an album's picture keep with it; the scan after it reads
// what changed and counts what is not there as gone. Never onto another library folder.
TEST(Scanner, ALibraryFolderFoundElsewhere) {
	const fs::path dir = test_files::temp_dir() / "scan-relocate";
	fs::remove_all(dir);
	const fs::path old_place = dir / "old", new_place = dir / "new";
	const auto write = [&](const fs::path& path, const Bytes& data) {
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
	};
	write(old_place / "Band/Album/01.flac", song("One", "Band", "Album", 1));
	write(old_place / "Band/Album/02.flac", song("Two", "Band", "Album", 2));
	write(old_place / "Band/Album/03.flac", song("Three", "Band", "Album", 3));
	write(old_place / "Band/Album/cover.jpg", {1, 2, 3});
	fs::create_directories(dir / "other");
	const std::string db = (dir / "library.db").generic_string();
	ScanOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	Library lib(db);
	const int64_t root = lib.add_root(old_place.generic_string());
	lib.add_root((dir / "other").generic_string());
	scan(lib, options);
	const auto id = [&](const std::string& title) {
		for (const TrackRow& t : lib.search(title).tracks)
			if (t.title == title) return t.id;
		return (int64_t)0;
	};
	const int64_t one = id("One"), two = id("Two"), three = id("Three");
	ASSERT_NE(one * two * three, 0);
	lib.set_rating(one, 9);
	lib.correct(two, "title", "Second");
	const int64_t list = lib.add_playlist("Keep");
	lib.add_to_playlist(list, {PlaylistAddition{one, {}, {}, {}, {}, 0}, PlaylistAddition{three, {}, {}, {}, {}, 0}});
	scan(lib, options);

	fs::copy(old_place, new_place, fs::copy_options::recursive);
	fs::remove_all(old_place);
	fs::remove(new_place / "Band/Album/03.flac");
	write(new_place / "Band/Album/02.flac", song("Two", "Band", "Album", 2, "tagged anew"));
	const Library::Relocation look = lib.look_at_relocation(root, new_place.generic_string() + "/");
	EXPECT_EQ(look.known, 3);
	EXPECT_EQ(look.there, 1);
	EXPECT_EQ(look.reread.size(), 1u);
	EXPECT_EQ(look.not_there, 1);
	EXPECT_EQ(look.not_there_first, (Names{"Band/Album/03.flac"}));
	EXPECT_EQ(lib.roots().front().path, old_place.generic_string());   // looking changes nothing
	EXPECT_TRUE(lib.look_at_relocation(root, new_place.generic_string(), [] { return true; }).cancelled);

	ASSERT_FALSE(lib.relocate_root(lib.look_at_relocation(root, (dir / "other").generic_string())));
	fs::copy(new_place / "Band", dir / "other/Band", fs::copy_options::recursive);
	const auto taken = lib.look_at_relocation(root, (dir / "other").generic_string());
	ASSERT_GT(taken.there, 0);
	EXPECT_FALSE(lib.relocate_root(taken));
	fs::rename(dir / "other/Band", dir / "aside");
	ASSERT_TRUE(lib.relocate_root(look));
	bool found = false;
	for (const Library::Root& r : lib.roots()) found = found || (r.id == root && r.path == new_place.generic_string());
	EXPECT_TRUE(found);
	{
		Db raw(db);
		Statement paths = raw.prepare("SELECT path FROM playlist_items ORDER BY position");
		Names kept;
		while (paths.step()) kept.push_back(paths.text(0));
		EXPECT_EQ(kept, (Names{(new_place / "Band/Album/01.flac").generic_string(), (new_place / "Band/Album/03.flac").generic_string()}));
	}
	ASSERT_EQ(lib.albums().size(), 1u);
	EXPECT_EQ(lib.albums().front().cover, (new_place / "Band/Album/cover.jpg").generic_string());

	const ScanResult r = scan(lib, options);
	EXPECT_EQ(r.missing, 1u);
	EXPECT_EQ(r.added, 0u);
	TrackRow t;
	ASSERT_TRUE(lib.track(one, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.rating, 9);
	ASSERT_TRUE(lib.track(two, t));
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.title, "Second");
	ASSERT_TRUE(lib.track(three, t));
	EXPECT_FALSE(t.present);
	const auto entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_TRUE(entries[0].there);
	EXPECT_EQ(entries[0].track.id, one);
}

TEST(Scanner, RelocationDetectsAReplacementOfTheSameSizeAndTime) {
	Tree tree("scan-relocation-signature");
	tree.put("old/01.flac", song("One", "Band", "Album", 1));
	tree.scan();
	const auto original = tree.root / "old/01.flac";
	const auto to = tree.root / "destination";
	tree.put("destination/old/01.flac", song("Two", "Pair", "Other", 2));
	const auto replacement = to / "old/01.flac";
	ASSERT_EQ(fs::file_size(original), fs::file_size(replacement));
	fs::last_write_time(replacement, fs::last_write_time(original));
	fs::remove(original);
	const auto preview = tree.lib.look_at_relocation(tree.id, to.generic_string());
	EXPECT_EQ(preview.there, 0);
	EXPECT_EQ(preview.reread.size(), 1u);
	EXPECT_EQ(tree.track_titles(), Names{"One"});
	ASSERT_TRUE(tree.lib.relocate_root(preview));
	EXPECT_EQ(tree.scan().changed, 1u);
	EXPECT_EQ(tree.track_titles(), Names{"Two"});
}

// Editions of one album, grouped by the listener: each stays an album of its own, the family
// outlives a new name for one of them and every scan, is shown as one where asked, and is taken
// apart again. Albums of the same title are never grouped by themselves; those whose files name
// the same MusicBrainz release group are only offered.
TEST(Scanner, EditionsOfOneAlbumAreGroupedByTheListener) {
	using namespace test_files;
	Tree tree("scan-editions");
	const auto edition = [](const std::string& title, const std::string& album, int track, const std::string& group) {
		Fields fields = {{"TITLE", title}, {"ARTIST", "Band"}, {"ALBUM", album}, {"ALBUMARTIST", "Band"}, {"TRACKNUMBER", std::to_string(track)}};
		if (!group.empty()) fields.emplace_back("MUSICBRAINZ_RELEASEGROUPID", group);
		return flac_tagged(fields);
	};
	tree.put("Band/Album (CD)/01.flac", edition("One", "Album", 1, "rg-1"));
	tree.put("Band/Album (CD)/02.flac", edition("Two", "Album", 2, "rg-1"));
	tree.put("Band/Album (SACD)/01.flac", edition("One", "Album", 1, "rg-1"));
	tree.put("Band/Album (Remaster)/01.flac", edition("One", "Album (Remastered)", 1, ""));
	tree.put("Band/Other/01.flac", edition("Else", "Other", 1, "rg-2"));
	tree.scan();
	const auto id_of = [&](const std::string& folder) {
		for (const AlbumRow& a : tree.lib.albums())
			for (const TrackRow& t : tree.lib.album_tracks(a.id))
				if (t.path.find("/" + folder + "/") != std::string::npos) return a.id;
		return (int64_t)0;
	};
	const int64_t cd = id_of("Album (CD)"), sacd = id_of("Album (SACD)"), remaster = id_of("Album (Remaster)"), other = id_of("Other");
	ASSERT_TRUE(cd && sacd && remaster && other);
	ASSERT_NE(cd, sacd);                                          // two folders: two albums, whatever their names
	// Nothing is grouped by itself; the release group is offered, the remaster without one is not.
	EXPECT_TRUE(tree.lib.editions().empty());
	ASSERT_EQ(tree.lib.release_group_editions(cd).size(), 1u);
	EXPECT_EQ(tree.lib.release_group_editions(cd)[0].id, sacd);
	EXPECT_TRUE(tree.lib.release_group_editions(remaster).empty());
	EXPECT_EQ(tree.lib.summary().album_families, 4);

	tree.lib.group_editions(cd, sacd);
	tree.lib.group_editions(remaster, cd);                        // into the same family
	EXPECT_TRUE(tree.lib.release_group_editions(cd).empty());     // grouped already
	ASSERT_EQ(tree.lib.editions_of(cd).size(), 2u);
	EXPECT_EQ(tree.lib.summary().albums, 4);
	EXPECT_EQ(tree.lib.summary().album_families, 2);
	AlbumRow row;
	ASSERT_TRUE(tree.lib.album(sacd, row));
	EXPECT_EQ(row.editions, 3);
	EXPECT_EQ(tree.lib.album_tracks(cd).size(), 2u);              // each still an album of its own
	// Together: one tile for the family, the one preferred where the listener said which.
	AlbumQuery together;
	together.editions_together = true;
	together.order = AlbumQuery::Order::Title;
	EXPECT_EQ(tree.lib.albums(together).size(), 2u);
	tree.lib.prefer_edition(sacd);
	std::vector<int64_t> shown;
	for (const AlbumRow& a : tree.lib.albums(together)) shown.push_back(a.id);
	EXPECT_EQ(shown, (std::vector<int64_t>{sacd, other}));
	together.limit = 1;
	together.offset = 1;
	ASSERT_EQ(tree.lib.albums(together).size(), 1u);
	EXPECT_EQ(tree.lib.albums(together)[0].id, other);
	EXPECT_EQ(tree.lib.albums().size(), 4u);                      // apart unless asked

	// A new name for one of them (another album row, as names make albums): the family follows its tracks.
	ASSERT_TRUE(tree.lib.correct(tree.lib.album_tracks(remaster)[0].id, "album", "Album (2011 Remaster)"));
	tree.scan();
	const int64_t renamed = id_of("Album (Remaster)");
	ASSERT_TRUE(tree.lib.album(renamed, row));
	EXPECT_EQ(row.title, "Album (2011 Remaster)");
	EXPECT_EQ(row.editions, 3);
	tree.scan();
	EXPECT_EQ(tree.lib.editions_of(cd).size(), 2u);

	// Taken apart: the remaster leaves; then the SACD, and a family of one is none.
	tree.lib.ungroup_edition(renamed);
	EXPECT_EQ(tree.lib.editions_of(cd).size(), 1u);
	tree.lib.ungroup_edition(sacd);
	EXPECT_TRUE(tree.lib.editions().empty());
	EXPECT_EQ(tree.lib.summary().album_families, 4);

	// Two families, each with an edition preferred, grouped into one: one edition stays preferred,
	// the one of the family the listener began from (both stayed so, and "together" showed two tiles).
	tree.lib.group_editions(cd, sacd);
	tree.lib.prefer_edition(sacd);
	tree.lib.group_editions(renamed, other);
	tree.lib.prefer_edition(other);
	tree.lib.group_editions(cd, renamed);
	const auto all = tree.lib.editions();
	ASSERT_EQ(all.size(), 4u);
	int preferred = 0;
	for (const auto& [album, e] : all) {
		EXPECT_EQ(e.family, all.at(cd).family);
		EXPECT_EQ(e.albums, 4);
		preferred += e.preferred;
	}
	EXPECT_EQ(preferred, 1);
	EXPECT_TRUE(all.at(sacd).preferred);
	together.limit = 0;
	together.offset = 0;
	shown.clear();
	for (const AlbumRow& a : tree.lib.albums(together)) shown.push_back(a.id);
	EXPECT_EQ(shown, (std::vector<int64_t>{sacd}));
	// Begun from a family with none preferred, the other's choice stays.
	tree.lib.ungroup_edition(renamed);
	tree.lib.ungroup_edition(other);
	tree.lib.group_editions(renamed, other);
	tree.lib.group_editions(renamed, cd);
	int kept = 0;
	for (const auto& [album, e] : tree.lib.editions()) kept += e.preferred;
	EXPECT_EQ(kept, 1);
	EXPECT_TRUE(tree.lib.editions().at(sacd).preferred);
}

// The booklets of an album: documents in its folders, or in a folder below the one above all of
// them where no other album's music lies; a booklet by name first.
TEST(Scanner, AnAlbumsBooklets) {
	using namespace test_files;
	Tree tree("scan-booklets");
	tree.put("Band/Album/CD1/01.flac", song("One", "Band", "Album", 1));
	tree.put("Band/Album/CD2/01.flac", song("Two", "Band", "Album", 2));
	tree.put("Band/Album/Artwork/notes.PDF", Bytes(20, 1));
	tree.put("Band/Album/Digital Booklet - Album.pdf", Bytes(20, 2));
	tree.put("Band/Album/cover.jpg", Bytes(20, 3));
	tree.put("Band/Single/01.flac", song("Lone", "Band", "Single", 1));
	tree.put("Band/Single/Bonus/01.flac", song("Extra", "Band", "Bonus", 1));
	tree.put("Band/Single/Bonus/bonus booklet.pdf", Bytes(20, 4));     // another album's
	tree.put("Loose.flac", song("Loose", "Band", "Loose", 1));
	tree.put("manual.pdf", Bytes(20, 5));                              // at the top of the library folder: nobody's but its own folder's
	tree.scan();
	const auto album = [&](const std::string& title) {
		for (const AlbumRow& a : tree.lib.albums())
			if (a.title == title) return a.id;
		return (int64_t)0;
	};
	const std::string base = tree.root.generic_string();
	EXPECT_EQ(tree.lib.booklets_of(album("Album")), (std::vector<std::string>{base + "/Band/Album/Digital Booklet - Album.pdf", base + "/Band/Album/Artwork/notes.PDF"}));
	EXPECT_TRUE(tree.lib.booklets_of(album("Single")).empty());
	EXPECT_EQ(tree.lib.booklets_of(album("Bonus")), (std::vector<std::string>{base + "/Band/Single/Bonus/bonus booklet.pdf"}));
	EXPECT_EQ(tree.lib.booklets_of(album("Loose")), (std::vector<std::string>{base + "/manual.pdf"}));
	// Gone with the next scan.
	fs::remove(tree.root / "Band/Album/Artwork/notes.PDF");
	tree.scan();
	EXPECT_EQ(tree.lib.booklets_of(album("Album")).size(), 1u);
}
