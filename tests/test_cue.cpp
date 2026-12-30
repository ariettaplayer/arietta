// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Cue sheets, and the parts of a file they name played as tracks.
#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "engine/cue.h"
#include "engine/ffmpeg_source.h"
#include "engine/player.h"
#include "engine/source.h"
#include "library/probe.h"
#include "fake_output.h"
#include "tag_test_files.h"
#include "test_files.h"

extern "C" {
#include <libavformat/avformat.h>
}

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

// A folder of the test's own with files in it.
fs::path folder(const std::string& name) {
	const fs::path dir = test_files::temp_dir() / name;
	fs::remove_all(dir);
	fs::create_directories(dir);
	return dir;
}
void put(const fs::path& path, const std::string& text) {
	std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
	std::fwrite(text.data(), 1, text.size(), f);
	std::fclose(f);
}
void put(const fs::path& path, const Bytes& bytes) { put(path, std::string(bytes.begin(), bytes.end())); }

// Six seconds of stereo 16-bit audio at 44.1 kHz that is different everywhere.
Bytes album_audio() {
	std::mt19937 rng(99);
	Bytes pcm(6 * 44100 * 4);
	for (auto& b : pcm) b = (uint8_t)rng();
	return pcm;
}

const char* const kSheet =
	"REM GENRE \"Folk Rock\"\r\n"
	"REM DATE 1972\r\n"
	"REM COMMENT \"made by a ripping program\"\r\n"
	"PERFORMER \"The Two of Them\"\r\n"
	"TITLE \"Greatest Hits\"\r\n"
	"FILE \"album.flac\" WAVE\r\n"
	"  TRACK 01 AUDIO\r\n"
	"    TITLE \"First Song\"\r\n"
	"    PERFORMER \"The Two of Them\"\r\n"
	"    ISRC USABC7200001\r\n"
	"    INDEX 01 00:00:00\r\n"
	"  TRACK 02 AUDIO\r\n"
	"    TITLE \"Second \\ Song\"\r\n"
	"    INDEX 00 00:01:50\r\n"
	"    INDEX 01 00:02:00\r\n"
	"  TRACK 03 AUDIO\r\n"
	"    TITLE \"Third Song\"\r\n"
	"    PERFORMER \"A Guest\"\r\n"
	"    INDEX 01 00:04:37\r\n";

// A Matroska file of 16-bit samples in one channel at 4 kHz, each sample the count of samples
// before it (wrapping round), with chapters (from, title, artist).
struct Chapter {
	double from;
	std::string title, artist;
};
constexpr int kChapterRate = 4000;
int16_t counted(int64_t sample) { return (int16_t)(sample % 30011); }
void write_chaptered(const std::string& path, double seconds, const std::vector<Chapter>& chapters) {
	AVFormatContext* oc = nullptr;
	ASSERT_GE(avformat_alloc_output_context2(&oc, nullptr, "matroska", path.c_str()), 0);
	AVStream* audio = avformat_new_stream(oc, nullptr);
	audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
	audio->codecpar->codec_id = AV_CODEC_ID_PCM_S16LE;
	audio->codecpar->sample_rate = kChapterRate;
	audio->codecpar->bits_per_coded_sample = 16;
	av_channel_layout_default(&audio->codecpar->ch_layout, 1);
	audio->time_base = {1, kChapterRate};
	oc->chapters = static_cast<AVChapter**>(av_calloc(chapters.size(), sizeof(AVChapter*)));
	for (size_t i = 0; i < chapters.size(); ++i) {
		AVChapter* c = static_cast<AVChapter*>(av_mallocz(sizeof(AVChapter)));
		c->id = (int64_t)i + 1;
		c->time_base = {1, 1000};
		c->start = std::llround(chapters[i].from * 1000);
		c->end = i + 1 < chapters.size() ? std::llround(chapters[i + 1].from * 1000) : std::llround(seconds * 1000);
		av_dict_set(&c->metadata, "title", chapters[i].title.c_str(), 0);
		if (!chapters[i].artist.empty()) av_dict_set(&c->metadata, "artist", chapters[i].artist.c_str(), 0);
		oc->chapters[oc->nb_chapters++] = c;
	}
	ASSERT_GE(avio_open(&oc->pb, path.c_str(), AVIO_FLAG_WRITE), 0);
	ASSERT_GE(avformat_write_header(oc, nullptr), 0);
	AVPacket* pkt = av_packet_alloc();
	const int64_t total = std::llround(seconds * kChapterRate);
	for (int64_t at = 0; at < total; at += kChapterRate) {
		const int n = (int)std::min<int64_t>(kChapterRate, total - at);
		av_new_packet(pkt, 2 * n);
		for (int i = 0; i < n; ++i) {
			const int16_t v = counted(at + i);
			pkt->data[2 * i] = (uint8_t)v;
			pkt->data[2 * i + 1] = (uint8_t)((uint16_t)v >> 8);
		}
		pkt->stream_index = audio->index;
		pkt->pts = pkt->dts = av_rescale_q(at, {1, kChapterRate}, audio->time_base);   // (the muxer's own time base: milliseconds)
		pkt->duration = av_rescale_q(n, {1, kChapterRate}, audio->time_base);
		pkt->flags = AV_PKT_FLAG_KEY;
		av_interleaved_write_frame(oc, pkt);
	}
	av_packet_free(&pkt);
	av_write_trailer(oc);
	avio_closep(&oc->pb);
	avformat_free_context(oc);
}

}  // namespace

// FLAC's cue sheet block (what rippers write into an image of a disc): each track from its index
// 1, so the pause before a track (index 0) is the end of the one before; data tracks left out;
// its ISRC and pre-emphasis kept; no names, so a track is "Track N" with the file's other names.
// A sheet in the tags or beside the file counts first; a block that is no use is not used.
TEST(Cue, FlacsOwnCueSheetBlock) {
	const fs::path dir = folder("cue-block");
	const Bytes pcm = album_audio();
	const uint64_t second = 2 * 44100, third = 4 * 44100 + 37 * 588, end = 6 * 44100;
	std::vector<test_files::FlacCueTrack> block = {
		{0, 1, "USABC7200001", true, false, {{0, 1}}},
		{second - 10 * 588, 2, "", true, false, {{0, 0}, {10 * 588, 1}}},   // ten CD frames of pause before it
		{third, 3, "", true, true, {{0, 1}}},
		{end, 170, "", true, false, {}},
	};
	const auto image = [&](const std::vector<test_files::FlacCueTrack>& tracks, const test_files::Fields& tags = {{"ALBUM", "As the Tags Say"}, {"ARTIST", "Tagged"}}) {
		Bytes f = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments(tags));
		const Bytes cue = test_files::flac_cue_block(tracks);
		Bytes block = {5, (uint8_t)(cue.size() >> 16), (uint8_t)(cue.size() >> 8), (uint8_t)cue.size()};   // (not the last block)
		block.insert(block.end(), cue.begin(), cue.end());
		f.insert(f.begin() + 42, block.begin(), block.end());
		return f;
	};
	const std::string path = (dir / "disc.flac").generic_string();
	put(path, image(block));
	CueSheet sheet;
	ASSERT_TRUE(read_flac_cue_block(path, sheet));
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_DOUBLE_EQ(sheet.tracks[0].from, 0);
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 2.0);
	EXPECT_EQ(sheet.tracks[0].isrc, "USABC7200001");
	EXPECT_DOUBLE_EQ(sheet.tracks[1].from, 2.0);
	EXPECT_NEAR(sheet.tracks[1].to, 4.0 + 37 / 75.0, 1e-9);
	EXPECT_EQ(sheet.tracks[1].isrc, "");
	EXPECT_DOUBLE_EQ(sheet.tracks[2].to, 0);
	EXPECT_FALSE(sheet.tracks[1].preemphasis);
	EXPECT_TRUE(sheet.tracks[2].preemphasis);
	EXPECT_EQ(sheet.tracks[2].number, 3);
	EXPECT_EQ(sheet.tracks[2].file, path);

	const std::vector<TrackRef> tracks = expand_path(path);
	ASSERT_EQ(tracks.size(), 3u);
	auto two = open_source(tracks[1]);
	EXPECT_EQ(two->info().title, "Track 2");
	EXPECT_EQ(two->info().album, "As the Tags Say");
	EXPECT_EQ(two->info().artist, "Tagged");
	EXPECT_FALSE(two->emphasised());
	EXPECT_EQ(test_files::read_all(*two), Bytes(pcm.begin() + (long)second * 4, pcm.begin() + (long)third * 4));
	EXPECT_TRUE(open_source(tracks[2])->emphasised());

	// An ID3 tag in front of the file, which some programs write.
	Bytes tagged = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 20};
	tagged.resize(30, 0);
	const Bytes rest = image(block);
	tagged.insert(tagged.end(), rest.begin(), rest.end());
	put(dir / "tagged.flac", tagged);
	EXPECT_TRUE(read_flac_cue_block((dir / "tagged.flac").generic_string(), sheet));
	EXPECT_EQ(sheet.tracks.size(), 3u);

	// A data track (an enhanced CD): the audio before it ends where it begins.
	std::vector<test_files::FlacCueTrack> mixed = block;
	mixed[1].audio = false;
	put(dir / "mixed.flac", image(mixed));
	ASSERT_TRUE(read_flac_cue_block((dir / "mixed.flac").generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 2u);
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 2.0);
	EXPECT_EQ(sheet.tracks[1].number, 3);

	// A sheet in the tags names the tracks; the block is not looked at.
	put(dir / "named.flac", image(block, {{"CUESHEET", "FILE \"x.wav\" WAVE\nTRACK 01 AUDIO\nTITLE \"Named\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Also\"\nINDEX 01 00:05:00\n"}}));
	const std::vector<TrackRef> named = expand_path((dir / "named.flac").generic_string());
	ASSERT_EQ(named.size(), 2u);
	EXPECT_EQ(open_source(named[1])->info().title, "Also");

	// No use: one audio track, tracks out of order, a block cut short. The file is one track.
	std::vector<test_files::FlacCueTrack> one = {block[0], block[3]};
	std::vector<test_files::FlacCueTrack> backwards = block;
	std::swap(backwards[1], backwards[2]);
	for (const auto& [name, content] : std::vector<std::pair<std::string, Bytes>>{{"one.flac", image(one)}, {"backwards.flac", image(backwards)}}) {
		put(dir / name, content);
		EXPECT_FALSE(read_flac_cue_block((dir / name).generic_string(), sheet)) << name;
		EXPECT_EQ(expand_path((dir / name).generic_string()).size(), 1u) << name;
	}
	const Bytes whole = test_files::flac_cue_block(block);
	EXPECT_TRUE(parse_flac_cue_block(whole.data(), whole.size(), 44100, path, sheet));
	EXPECT_FALSE(parse_flac_cue_block(whole.data(), whole.size() - 20, 44100, path, sheet));
	EXPECT_FALSE(parse_flac_cue_block(whole.data(), 395, 44100, path, sheet));
	EXPECT_FALSE(parse_flac_cue_block(whole.data(), whole.size(), 0, path, sheet));
}

// Chapters a long file names of itself are its tracks: each to where the next begins, the first
// from the beginning, with the chapters' titles and artists and the file's other names. A short
// file with chapters is one track.
TEST(Cue, TheChaptersOfALongFile) {
	const fs::path dir = folder("cue-chapters");
	const std::string book = (dir / "book.mka").generic_string();
	write_chaptered(book, 610, {{1.0, "Opening", ""}, {200.5, "The Middle", "Someone"}, {400, "The End", ""}});
	EXPECT_TRUE(may_hold_chapters(book));
	EXPECT_FALSE(may_hold_chapters("/films/film.mkv"));
	double seconds = 0;
	EXPECT_EQ(file_chapters(book, &seconds).size(), 3u);
	EXPECT_NEAR(seconds, 610, 0.01);
	CueSheet sheet;
	ASSERT_TRUE(read_chapters(book, sheet));
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_EQ(sheet.tracks[0].title, "Opening");
	EXPECT_DOUBLE_EQ(sheet.tracks[0].from, 0);
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 200.5);
	EXPECT_EQ(sheet.tracks[1].title, "The Middle");
	EXPECT_EQ(sheet.tracks[1].performer, "Someone");
	EXPECT_DOUBLE_EQ(sheet.tracks[2].from, 400);
	EXPECT_DOUBLE_EQ(sheet.tracks[2].to, 0);

	const std::vector<TrackRef> tracks = expand_path(book);
	ASSERT_EQ(tracks.size(), 3u);
	auto middle = open_source(tracks[1]);
	EXPECT_EQ(middle->info().title, "The Middle");
	EXPECT_EQ(middle->info().artist, "Someone");
	EXPECT_EQ(middle->info().track_number, 2u);
	const Bytes heard = test_files::read_all(*middle);
	ASSERT_EQ(heard.size(), (size_t)((400 - 200.5) * kChapterRate) * 2);
	EXPECT_EQ((int16_t)(heard[0] | heard[1] << 8), counted(802000));
	EXPECT_EQ((int16_t)(heard[heard.size() - 2] | heard[heard.size() - 1] << 8), counted(1600000 - 1));
	EXPECT_EQ(test_files::read_all(*open_source(tracks[2])).size(), (size_t)((610 - 400) * kChapterRate) * 2);

	const std::string short_one = (dir / "short.mka").generic_string();
	write_chaptered(short_one, 120, {{0, "One", ""}, {60, "Two", ""}});
	EXPECT_FALSE(read_chapters(short_one, sheet));
	EXPECT_EQ(expand_path(short_one).size(), 1u);
}

// A sheet that names a file on another computer ("\\\\server\\share\\..." on Windows, kept as
// "//server/share/...") is not followed there: looking the name up on Windows signs in to that
// computer with the listener's name. The file beside the sheet is meant instead, as for a sheet
// written on another computer. POSIX reads "//tmp/x" as this computer's "/tmp/x", which lets the
// test see whether the name was looked up.
TEST(Cue, ASheetDoesNotLeadToAnotherComputer) {
#ifdef _WIN32
	GTEST_SKIP() << "on Windows such a name would be looked up on the network; the rule is the same code on every system";
#endif
	const fs::path dir = folder("cue-another-computer");
	const fs::path far = folder("cue-another-computer-far");
	put(far / "album.wav", "RIFF");
	const std::string named = "/" + (far / "album.wav").generic_string();   // "//tmp/..."
	ASSERT_EQ(named.substr(0, 2), "//");
	CueSheet sheet;
	ASSERT_TRUE(parse_cue("FILE \"" + named + "\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n", dir.generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 1u);
	EXPECT_EQ(sheet.tracks[0].file, (dir / "album.wav").generic_string());
}

// What a sheet for a set says: the files in the folders below it, which disc it is of how many, and a
// data track whose name is not the album's.
TEST(Cue, ASetsSheetAndADataTrack) {
	const fs::path dir = folder("cue-set");
	fs::create_directories(dir / "CD1");
	put(dir / "CD1" / "01 One.flac", "x");
	put(dir / "01 One.flac", "another");
	put(dir / "02 Two.flac", "x");
	CueSheet sheet;
	ASSERT_TRUE(parse_cue("PERFORMER \"Band\"\nTITLE \"Real Album\"\nREM DISCNUMBER 2\nREM TOTALDISCS 3\nFILE \"CD1\\01 One.wav\" WAVE\n"
	                      "  TRACK 01 MODE1/2352\n    TITLE \"Data Track\"\n    PERFORMER \"Nobody\"\n    INDEX 01 00:00:00\n"
	                      "  TRACK 02 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:02:00\nFILE \"CD9\\02 Two.wav\" WAVE\n  TRACK 03 AUDIO\n    INDEX 01 00:00:00\n"
	                      "FILE \"..\\02 Two.wav\" WAVE\n  TRACK 04 AUDIO\n    INDEX 01 00:00:00\n", dir.generic_string(), sheet));
	EXPECT_EQ(sheet.title, "Real Album");
	EXPECT_EQ(sheet.performer, "Band");
	EXPECT_EQ(sheet.disc, 2);
	EXPECT_EQ(sheet.discs, 3);
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_EQ(sheet.tracks[0].title, "One");
	EXPECT_EQ(sheet.tracks[0].file, (dir / "CD1" / "01 One.flac").generic_string());
	EXPECT_EQ(sheet.tracks[1].file, (dir / "02 Two.flac").generic_string());       // no such folder here: beside the sheet, as ever
	EXPECT_EQ(sheet.tracks[2].file, (dir / "02 Two.flac").generic_string());       // never out of the sheet's folder
}

// A sheet left over in a folder of loose songs, its own files gone, is looked at for each of them: the
// folder was gone through for every missing file under every code page.
TEST(Cue, AnOldSheetAmongManyFilesCostsLittle) {
	const fs::path dir = folder("cue-many");
	for (int i = 0; i < 2000; ++i) put(dir / ("Loose Song " + std::to_string(i) + ".mp3"), "x");
	std::string sheet = "TITLE \"P\xF8\xED\x9Ati\"\n";
	for (int i = 1; i <= 12; ++i) sheet += "FILE \"" + std::to_string(i) + " P\xEDse\xF2.wav\" WAVE\nTRACK " + std::to_string(i) + " AUDIO\nINDEX 01 00:00:00\n";
	put(dir / "old.cue", sheet);
	const auto began = std::chrono::steady_clock::now();
	for (int i = 0; i < 10; ++i) EXPECT_EQ(cue_beside((dir / ("Loose Song " + std::to_string(i) + ".mp3")).generic_string()), "");
	const double each = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() / 10;
	std::printf("one old sheet among 2000 files: %.1f ms a song\n", each * 1000);
#ifdef _WIN32
	EXPECT_LT(each, 1.0);                          // (under Wine every look at a file costs several times what it does on Linux)
#else
	EXPECT_LT(each, 0.25);
#endif
}

TEST(Cue, ReadsASheet) {
	const fs::path dir = folder("cue-reads");
	put(dir / "album.cue", kSheet);
	CueSheet sheet;
	ASSERT_TRUE(read_cue((dir / "album.cue").generic_string(), sheet));
	EXPECT_EQ(sheet.title, "Greatest Hits");
	EXPECT_EQ(sheet.performer, "The Two of Them");
	EXPECT_EQ(sheet.date, "1972");
	EXPECT_EQ(sheet.genre, "Folk Rock");
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_EQ(sheet.tracks[0].number, 1);
	EXPECT_EQ(sheet.tracks[0].title, "First Song");
	EXPECT_EQ(sheet.tracks[0].isrc, "USABC7200001");
	EXPECT_EQ(sheet.tracks[0].file, (dir / "album.flac").generic_string());
	EXPECT_DOUBLE_EQ(sheet.tracks[0].from, 0);
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 2.0);                    // the pause before the second track belongs to the first
	EXPECT_EQ(sheet.tracks[1].title, "Second \\ Song");
	EXPECT_DOUBLE_EQ(sheet.tracks[1].from, 2.0);
	EXPECT_DOUBLE_EQ(sheet.tracks[1].to, 4.0 + 37 / 75.0);
	EXPECT_EQ(sheet.tracks[2].performer, "A Guest");
	EXPECT_DOUBLE_EQ(sheet.tracks[2].to, 0);                      // to the end of the file

	// One file per track, names without quotes, a byte order mark, text that is not UTF-8, a path
	// from the machine the sheet was made on.
	put(dir / "files.cue", "\xEF\xBB\xBFPERFORMER Caf\xE9 Band\nTITLE \"Per Track\"\nFILE 01 one.wav WAVE\nTRACK 01 AUDIO\nTITLE One\nINDEX 01 00:00:00\n"
	                       "FILE \"C:\\Music\\Rip\\02 two.wav\" WAVE\nTRACK 02 AUDIO\nINDEX 01 00:00:00\nTRACK 03 DATA\nINDEX 01 10:00:00\n");
	ASSERT_TRUE(read_cue((dir / "files.cue").generic_string(), sheet));
	EXPECT_EQ(sheet.performer, "Caf\xC3\xA9 Band");
	ASSERT_EQ(sheet.tracks.size(), 2u);                           // the data track is none of ours
	EXPECT_EQ(sheet.tracks[0].file, (dir / "01 one.wav").generic_string());
	EXPECT_EQ(sheet.tracks[0].title, "One");
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 0);
	EXPECT_EQ(sheet.tracks[1].file, (dir / "02 two.wav").generic_string());
	EXPECT_EQ(sheet.tracks[1].title, "");

	// What is no sheet.
	std::string why;
	put(dir / "empty.cue", "TITLE \"Nothing\"\n");
	EXPECT_FALSE(read_cue((dir / "empty.cue").generic_string(), sheet, &why));
	EXPECT_FALSE(why.empty());
	Bytes junk(5000);
	for (size_t i = 0; i < junk.size(); ++i) junk[i] = (uint8_t)(i * 37 + 11);
	put(dir / "junk.cue", junk);
	EXPECT_FALSE(read_cue((dir / "junk.cue").generic_string(), sheet));
	EXPECT_FALSE(read_cue((dir / "not-there.cue").generic_string(), sheet));
	put(dir / "odd.cue", "FILE \"a.wav\" WAVE\nTRACK 01 AUDIO\nINDEX 01 99:99:99\nTRACK 02 AUDIO\nINDEX 01 00:03:00\nTRACK 03 AUDIO\nINDEX 01 00:01:00\n");
	ASSERT_TRUE(read_cue((dir / "odd.cue").generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 2u);                           // a time that is none makes no track
	EXPECT_DOUBLE_EQ(sheet.tracks[0].to, 0);                      // and a track that would end before it starts runs to the end
}

// An album in a file per track, as the most used ripper writes its sheet when the pause
// before a track stays at the end of the file before: the track is named under one file and
// begins in the next.
TEST(Cue, ATrackNamedUnderOneFileThatBeginsInTheNext) {
	const fs::path dir = folder("cue-pauses");
	for (const char* name : {"01 - One.wav", "02 - Two.wav", "03 - Three.wav", "04 - Four.wav"}) put(dir / name, "x");
	put(dir / "album.cue", "PERFORMER \"The Four\"\nTITLE \"Pauses\"\n"
	                       "FILE \"01 - One.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:00:00\n"
	                       "  TRACK 02 AUDIO\n    TITLE \"Two\"\n    PERFORMER \"A Guest\"\n    INDEX 00 03:58:20\n"
	                       "FILE \"02 - Two.wav\" WAVE\n    INDEX 01 00:00:00\n"
	                       // one without a pause before it, in the ordinary form
	                       "FILE \"03 - Three.wav\" WAVE\n  TRACK 03 AUDIO\n    TITLE \"Three\"\n    INDEX 01 00:00:00\n"
	                       "  TRACK 04 AUDIO\n    TITLE \"Four\"\n    INDEX 00 02:10:00\n"
	                       "FILE \"04 - Four.wav\" WAVE\n    INDEX 01 00:00:00\n");
	CueSheet sheet;
	ASSERT_TRUE(read_cue((dir / "album.cue").generic_string(), sheet));
	EXPECT_EQ(sheet.title, "Pauses");                             // a title after a FILE line is not the album's
	ASSERT_EQ(sheet.tracks.size(), 4u);
	const char* names[] = {"01 - One.wav", "02 - Two.wav", "03 - Three.wav", "04 - Four.wav"};
	const char* titles[] = {"One", "Two", "Three", "Four"};
	for (size_t i = 0; i < 4; ++i) {
		EXPECT_EQ(sheet.tracks[i].file, (dir / names[i]).generic_string()) << i;
		EXPECT_EQ(sheet.tracks[i].title, titles[i]) << i;
		EXPECT_EQ(sheet.tracks[i].number, (int)i + 1);
		EXPECT_DOUBLE_EQ(sheet.tracks[i].from, 0) << i;           // each file from its beginning
		EXPECT_DOUBLE_EQ(sheet.tracks[i].to, 0) << i;             // ... to its end: the pause is in the file before, and stays there
	}
	EXPECT_EQ(sheet.tracks[1].performer, "A Guest");
	// As tracks to play: four files, each whole.
	const std::vector<TrackRef> refs = cue_tracks((dir / "album.cue").generic_string());
	ASSERT_EQ(refs.size(), 4u);
	EXPECT_EQ(refs[3].path, (dir / "04 - Four.wav").generic_string());
	EXPECT_EQ(refs[3].subtrack, 0);

	// The other way a ripper may write it: the pause at the beginning of the track's own file.
	// The file is the track, pause and all: nothing of the disc is left out between two tracks.
	put(dir / "before.cue", "FILE \"01 - One.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
	                        "FILE \"02 - Two.wav\" WAVE\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:02:00\n");
	ASSERT_TRUE(read_cue((dir / "before.cue").generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 2u);
	EXPECT_DOUBLE_EQ(sheet.tracks[1].from, 0);
	EXPECT_DOUBLE_EQ(sheet.tracks[1].to, 0);
}

TEST(Cue, FindsTheSheetOfAFile) {
	const fs::path dir = folder("cue-finds");
	put(dir / "album.flac", "x");
	EXPECT_EQ(cue_beside((dir / "album.flac").generic_string()), "");
	put(dir / "Some Other Name.cue", kSheet);                     // names album.flac
	EXPECT_EQ(cue_beside((dir / "album.flac").generic_string()), (dir / "Some Other Name.cue").generic_string());
	put(dir / "album.flac.cue", kSheet);
	EXPECT_EQ(cue_beside((dir / "album.flac").generic_string()), (dir / "album.flac.cue").generic_string());
	put(dir / "album.cue", kSheet);
	EXPECT_EQ(cue_beside((dir / "album.flac").generic_string()), (dir / "album.cue").generic_string());
	put(dir / "single.flac", "x");
	EXPECT_EQ(cue_beside((dir / "single.flac").generic_string()), "");    // no sheet names it
}

// Two files of one name, one beside the sheet and one in the folder below that the sheet names: the sheet is that
// one's alone. (Matched by their names, the file above was played as the one below, and the library cut it up by the
// other's tracks.)
TEST(Cue, ASheetIsTheFilesItNamesAndNotAnothersOfThatName) {
	const fs::path dir = folder("cue-two-of-a-name");
	fs::create_directories(dir / "CD1");
	const Bytes above = test_files::wav(2, 44100, 16, album_audio()), below = test_files::wav(2, 44100, 16, Bytes(3 * 44100 * 4, 7));
	put(dir / "album.wav", above);
	put(dir / "CD1" / "album.wav", below);
	const std::string a = (dir / "album.wav").generic_string(), b = (dir / "CD1" / "album.wav").generic_string();
	const std::string sheet = "TITLE \"The Set\"\nFILE \"CD1\\album.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    PERFORMER \"Band\"\n    FLAGS PRE\n    INDEX 01 00:00:00\n"
	                          "  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 01 00:01:00\n";
	for (const char* name : {"set.cue", "album.cue"}) {              // (a sheet called like the file above says no more about it)
		SCOPED_TRACE(name);
		fs::remove(dir / "set.cue");
		put(dir / name, sheet);
		EXPECT_EQ(cue_beside(a), "");
		const std::vector<TrackRef> whole = expand_path(a);
		ASSERT_EQ(whole.size(), 1u);
		EXPECT_EQ(whole[0].path, a);
		EXPECT_EQ(whole[0].subtrack, -1);
		const FileRecord record = probe_file(a);
		ASSERT_EQ(record.tracks.size(), 1u) << record.problem;
		EXPECT_EQ(record.tracks[0].subtrack, -1);
		EXPECT_FALSE(open_source({a})->emphasised());
		// The sheet itself is the file below, each track by its name and with its pre-emphasis.
		const std::vector<TrackRef> parts = expand_path((dir / name).generic_string());
		ASSERT_EQ(parts.size(), 2u);
		EXPECT_EQ(parts[0].path, b);
		const auto one = open_source(parts[0]), two = open_source(parts[1]);
		EXPECT_EQ(one->info().title, "One");
		EXPECT_EQ(one->info().artist, "Band");
		EXPECT_EQ(one->info().album, "The Set");
		EXPECT_TRUE(one->emphasised());
		EXPECT_EQ(two->info().title, "Two");
		EXPECT_EQ(two->info().track_number, 2u);
		EXPECT_FALSE(two->emphasised());
	}
	// The file above has a sheet of its own as well: each its own.
	put(dir / "mine.cue", "TITLE \"Mine\"\nFILE \"album.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:04:00\n");
	const std::vector<TrackRef> mine = expand_path(a);
	ASSERT_EQ(mine.size(), 2u);
	EXPECT_EQ(mine[1].path, a);
	EXPECT_DOUBLE_EQ(mine[1].from, 4.0);
	EXPECT_EQ(open_source(mine[1])->info().title, "Second");
	const FileRecord record = probe_file(a);
	ASSERT_EQ(record.tracks.size(), 2u);
	EXPECT_EQ(record.tracks[1].tags.album, "Mine");
}

// A file cut up by one sheet, and another way by others: each part has what its own sheet says of it, its name and
// above all its pre-emphasis. (Of the part of that number the other one spoke of other music.)
TEST(Cue, APartIsWhatTheSheetThatCutsItSoSays) {
	const fs::path dir = folder("cue-two-sheets");
	fs::create_directories(dir / "CD1");
	put(dir / "CD1" / "record.wav", test_files::wav(2, 44100, 16, Bytes(5 * 44100 * 4, 7)));
	const auto sheet = [](const char* file, const char* first, const char* second, const char* at, bool pre) {
		return std::string("FILE \"") + file + "\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"" + first + "\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"" + second + "\"\n" + (pre ? "    FLAGS PRE\n" : "") + "    INDEX 01 00:" + at + ":00\n";
	};
	put(dir / "set.cue", sheet("CD1/record.wav", "Intro", "Right", "02", true));
	const auto said = [&](const fs::path& cue) {
		const std::vector<TrackRef> parts = expand_path(cue.generic_string());
		EXPECT_EQ(parts.size(), 2u);
		const auto part = open_source(parts.back());
		return part->info().title + (part->emphasised() ? " (pre-emphasis)" : "");
	};
	EXPECT_EQ(said(dir / "set.cue"), "Right (pre-emphasis)");
	put(dir / "CD1" / "record.cue", sheet("record.wav", "Start", "Other", "03", false));
	EXPECT_EQ(said(dir / "set.cue"), "Right (pre-emphasis)");
	EXPECT_EQ(said(dir / "CD1" / "record.cue"), "Other");
	// Two more beside it.
	put(dir / "CD1" / "a third.cue", sheet("record.wav", "One", "Third", "04", true));
	put(dir / "CD1" / "b fourth.cue", sheet("record.wav", "One", "Fourth", "01", false));
	EXPECT_EQ(said(dir / "set.cue"), "Right (pre-emphasis)");
	EXPECT_EQ(said(dir / "CD1" / "record.cue"), "Other");
	EXPECT_EQ(said(dir / "CD1" / "a third.cue"), "Third (pre-emphasis)");
	EXPECT_EQ(said(dir / "CD1" / "b fourth.cue"), "Fourth");
	// Its own sheet changed since (a little later now): the name still, the sound left as it is.
	TrackRef since = expand_path((dir / "CD1" / "a third.cue").generic_string()).back();
	for (const char* name : {"record.cue", "b fourth.cue"}) fs::remove(dir / "CD1" / name);
	fs::remove(dir / "set.cue");
	since.from -= 0.5;
	const auto part = open_source(since);
	EXPECT_EQ(part->info().title, "Third");
	EXPECT_FALSE(part->emphasised());
}

// The sheet the listener opened is the one that speaks, wherever the music lies under it and whatever other sheets lie
// nearer to it (one that takes the whole file for a single track among them), also for a file that is one track.
TEST(Cue, TheSheetOpenedSpeaksForItsPartsWhereverTheyLie) {
	const fs::path dir = folder("cue-opened");
	fs::create_directories(dir / "CD1" / "audio");
	const Bytes music = test_files::wav(2, 44100, 16, Bytes(3 * 44100 * 4, 7));
	for (const char* name : {"CD1/record.wav", "CD1/audio/record.wav", "CD1/audio/single.wav"}) put(dir / name, music);
	const auto sheet = [](const std::string& file, const char* first, const char* second) {
		return "FILE \"" + file + "\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"" + first + "\"\n    FLAGS PRE\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"" + second + "\"\n    INDEX 01 00:01:00\n";
	};
	const auto said = [&](const fs::path& cue) {
		std::string all;
		for (const TrackRef& part : expand_path(cue.generic_string())) {
			const auto source = open_source(part);
			all += source->info().title + (source->emphasised() ? " (pre-emphasis)" : "") + ", ";
		}
		return all;
	};
	put(dir / "deep.cue", sheet("CD1/audio/record.wav", "One", "Two"));
	EXPECT_EQ(said(dir / "deep.cue"), "One (pre-emphasis), Two, ");
	put(dir / "set.cue", sheet("CD1/record.wav", "One", "Two"));
	put(dir / "CD1" / "record.cue", "FILE \"record.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Local\"\n    INDEX 01 00:00:00\n");
	EXPECT_EQ(said(dir / "set.cue"), "One (pre-emphasis), Two, ");
	put(dir / "set.cue", sheet("CD1/record.wav", "Un", "Deux"));     // (cut the same by one nearer to it)
	put(dir / "CD1" / "record.cue", sheet("record.wav", "Uno", "Due"));
	EXPECT_EQ(said(dir / "set.cue"), "Un (pre-emphasis), Deux, ");
	EXPECT_EQ(said(dir / "CD1" / "record.cue"), "Uno (pre-emphasis), Due, ");
	put(dir / "singles.cue", "FILE \"CD1/audio/single.wav\" WAVE\n  TRACK 01 AUDIO\n    FLAGS PRE\n    INDEX 01 00:00:00\n");
	const std::vector<TrackRef> single = expand_path((dir / "singles.cue").generic_string());
	ASSERT_EQ(single.size(), 1u);
	EXPECT_TRUE(open_source(single[0])->emphasised());
	// Gone since: as if none had been opened.
	fs::remove(dir / "singles.cue");
	EXPECT_FALSE(open_source(single[0])->emphasised());
}

// The sheet of a set, above the folders of its discs, a file per track: what it says of a track holds for the file.
TEST(Cue, ASetsSheetSaysWhichOfTheFilesBelowHavePreEmphasis) {
	const fs::path dir = folder("cue-set-above");
	fs::create_directories(dir / "CD1");
	for (const char* name : {"01.wav", "02.wav"}) put(dir / "CD1" / name, test_files::wav(2, 44100, 16, Bytes(44100 * 4, 3)));
	put(dir / "set.cue", "FILE \"CD1/01.wav\" WAVE\n  TRACK 01 AUDIO\n    FLAGS PRE\n    INDEX 01 00:00:00\nFILE \"CD1/02.wav\" WAVE\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n");
	EXPECT_TRUE(open_source({(dir / "CD1" / "01.wav").generic_string()})->emphasised());
	EXPECT_FALSE(open_source({(dir / "CD1" / "02.wav").generic_string()})->emphasised());
	// One beside the file counts first.
	put(dir / "CD1" / "disc.cue", "FILE \"01.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	EXPECT_FALSE(open_source({(dir / "CD1" / "01.wav").generic_string()})->emphasised());
}

// An album copied with a sheet that names its file by the whole of its first place, which is still there: the copy is
// cut into its tracks too, and is what plays.
TEST(Cue, ACopiedAlbumsSheetIsTheCopysToo) {
	const fs::path first = folder("cue-first-place"), copy = folder("cue-copied-place");
	const Bytes audio = test_files::wav(2, 44100, 16, album_audio());
	const std::string named = (first / "album.wav").generic_string(), here = (copy / "album.wav").generic_string();
	const std::string sheet = "FILE \"" + named + "\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 01 00:02:00\n";
	for (const fs::path& dir : {first, copy}) {
		put(dir / "album.wav", audio);
		put(dir / "album.cue", sheet);
	}
	const std::vector<TrackRef> parts = expand_path(here);
	ASSERT_EQ(parts.size(), 2u);
	EXPECT_EQ(parts[0].path, here);
	EXPECT_EQ(parts[1].path, here);
	EXPECT_EQ(open_source(parts[1])->info().title, "Two");
	EXPECT_EQ(probe_file(here).tracks.size(), 2u);
	EXPECT_EQ(expand_path(named).size(), 2u);
}

// A sheet that comes back to a file it has left counts that file's tracks on, as everything that opens them does.
TEST(Cue, ASheetThatComesBackToAFile) {
	const fs::path dir = folder("cue-comes-back");
	for (const char* name : {"a.wav", "b.wav"}) put(dir / name, test_files::wav(2, 44100, 16, album_audio()));
	put(dir / "mix.cue", "FILE \"a.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:01:00\nFILE \"b.wav\" WAVE\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 01 00:00:00\n"
	                     "FILE \"a.wav\" WAVE\n  TRACK 03 AUDIO\n    TITLE \"Three\"\n    INDEX 01 00:03:00\n");
	const std::vector<TrackRef> parts = expand_path((dir / "mix.cue").generic_string());
	ASSERT_EQ(parts.size(), 3u);
	EXPECT_EQ(parts[2].subtrack, 1);
	EXPECT_DOUBLE_EQ(parts[2].from, 3.0);
	EXPECT_EQ(open_source(parts[2])->info().title, "Three");
}

// The sheet may be kept inside the audio file, as a tag: the file is then its tracks by itself.
// A sheet as the ripping program left it, naming WAV files (and in the code page of its
// day), beside files that have been made into FLAC since and are named as a disk of today
// names them.
TEST(Cue, ASheetThatNamesFilesThatHaveBecomeAnotherKindSince) {
	const fs::path dir = folder("cue-alike");
	put(dir / "01 - Pri\xC3\xA8re.flac", "x");
	put(dir / "02 - Second.flac", "x");
	put(dir / "03 - Third.wav", "x");
	put(dir / "03 - Third.flac", "x");
	put(dir / "album.cue", "PERFORMER \"Somebody\"\nTITLE \"Songs\"\nFILE \"01 - Pri\xE8re.wav\" WAVE\nTRACK 01 AUDIO\nTITLE \"Pri\xE8re\"\nINDEX 01 00:00:00\n"
	                       "FILE \"02 - Second.wav\" WAVE\nTRACK 02 AUDIO\nTITLE \"Second\"\nINDEX 01 00:00:00\n"
	                       "FILE \"03 - Third.wav\" WAVE\nTRACK 03 AUDIO\nTITLE \"Third\"\nINDEX 01 00:00:00\n"
	                       "FILE \"04 - Gone.wav\" WAVE\nTRACK 04 AUDIO\nTITLE \"Gone\"\nINDEX 01 00:00:00\n"
	                       "FILE \"05 - A Song Of The Road.flac\" WAVE\nTRACK 05 AUDIO\nINDEX 01 00:00:00\n"
	                       "FILE \"06 - LOUD.WAV\" WAVE\nTRACK 06 AUDIO\nINDEX 01 00:00:00\n"
	                       "FILE \"07 - Twice.flac\" WAVE\nTRACK 07 AUDIO\nINDEX 01 00:00:00\n");
	// Written where capitals and small letters are the same: the file whose name differs in nothing else.
	put(dir / "05 - A Song of the Road.flac", "x");
	put(dir / "06 - Loud.flac", "x");
	put(dir / "07 - twice.flac", "x");                  // two files fit the name: neither is taken
	put(dir / "07 - TWICE.flac", "x");
	CueSheet sheet;
	ASSERT_TRUE(read_cue((dir / "album.cue").generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 7u);
	EXPECT_EQ(sheet.tracks[4].file, (dir / "05 - A Song of the Road.flac").generic_string());
	EXPECT_EQ(sheet.tracks[5].file, (dir / "06 - Loud.flac").generic_string());
#if !defined(_WIN32) && !defined(__APPLE__)
	// (Where the disk takes capitals and small letters for the same, the two are one file.)
	EXPECT_EQ(sheet.tracks[6].file, (dir / "07 - Twice.flac").generic_string());
#endif
	EXPECT_EQ(sheet.tracks[0].title, "Pri\xC3\xA8re");
	EXPECT_EQ(sheet.tracks[0].file, (dir / "01 - Pri\xC3\xA8re.flac").generic_string());
	EXPECT_EQ(sheet.tracks[1].file, (dir / "02 - Second.flac").generic_string());
	EXPECT_EQ(sheet.tracks[2].file, (dir / "03 - Third.wav").generic_string());        // the file named is there: that one
	EXPECT_EQ(sheet.tracks[3].file, (dir / "04 - Gone.wav").generic_string());         // nothing of that name: as the sheet says
	// So the sheet is found for the files it means, and the sheet opened by itself is those files.
	EXPECT_EQ(cue_beside((dir / "02 - Second.flac").generic_string()), (dir / "album.cue").generic_string());
	const std::vector<TrackRef> tracks = cue_tracks((dir / "album.cue").generic_string());
	ASSERT_EQ(tracks.size(), 7u);
	EXPECT_EQ(tracks[0].path, (dir / "01 - Pri\xC3\xA8re.flac").generic_string());
	EXPECT_EQ(tracks[1].path, (dir / "02 - Second.flac").generic_string());
}

TEST(Cue, ASheetInsideTheFile) {
	const fs::path dir = folder("cue-inside");
	const Bytes pcm = album_audio();
	{
		// The sheet of an album in a file per track, kept inside one of its files (a ripper puts
		// it into each): it does not cut this file up. The file is one track.
		const std::string of_the_album = "PERFORMER \"The Four\"\nTITLE \"Pauses\"\nFILE \"01 - One.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 00 03:58:20\n"
		                                 "FILE \"02 - Two.wav\" WAVE\n    INDEX 01 00:00:00\nFILE \"03 - Three.wav\" WAVE\n  TRACK 03 AUDIO\n    INDEX 01 00:00:00\n";
		put(dir / "02 - Two.flac", test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments({{"TITLE", "Two"}, {"CUESHEET", of_the_album}})));
		CueSheet none;
		EXPECT_FALSE(read_embedded_cue((dir / "02 - Two.flac").generic_string(), none));
		EXPECT_TRUE(embedded_cue_tracks((dir / "02 - Two.flac").generic_string()).empty());
		const std::vector<TrackRef> as_it_is = expand_path((dir / "02 - Two.flac").generic_string());
		ASSERT_EQ(as_it_is.size(), 1u);
		EXPECT_EQ(as_it_is[0].subtrack, -1);
		CueSheet parsed;
		EXPECT_FALSE(parse_cue(of_the_album, dir.generic_string(), parsed, (dir / "02 - Two.flac").generic_string()));
		EXPECT_TRUE(parse_cue(of_the_album, dir.generic_string(), parsed));        // as a sheet beside the files it is theirs
		EXPECT_EQ(parsed.tracks.size(), 3u);
	}
	// The sheet names the file it was made for, which is not what the file is called now.
	std::string inside = kSheet;
	inside.replace(inside.find("album.flac"), 10, "CDImage.wav");
	const Bytes flac = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4,
	                                               test_files::vorbis_comments({{"ALBUM", "As the Tags Say"}, {"CUESHEET", inside}, {"ARTIST", "Tagged"}}));
	put(dir / "album.flac", flac);
	EXPECT_TRUE(may_hold_cue((dir / "album.flac").generic_string()));
	EXPECT_TRUE(may_hold_cue("/music/Album.WV"));
	EXPECT_FALSE(may_hold_cue("/music/album.mp3"));
	CueSheet sheet;
	ASSERT_TRUE(read_embedded_cue((dir / "album.flac").generic_string(), sheet));
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_EQ(sheet.title, "Greatest Hits");
	EXPECT_EQ(sheet.tracks[1].file, (dir / "album.flac").generic_string());
	EXPECT_DOUBLE_EQ(sheet.tracks[1].from, 2.0);
	EXPECT_NEAR(sheet.tracks[1].to, 4.0 + 37 / 75.0, 1e-9);

	const std::vector<TrackRef> tracks = expand_path((dir / "album.flac").generic_string());
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[2].path, (dir / "album.flac").generic_string());
	EXPECT_EQ(tracks[2].subtrack, 2);
	const size_t second = 2 * 44100 * 4, third = (size_t)(4 * 44100 + 37 * 588) * 4;
	auto two = open_source(tracks[1]);
	EXPECT_EQ(two->info().title, "Second \\ Song");
	EXPECT_EQ(two->info().album, "Greatest Hits");                // the sheet's word, not the tag's, as with a sheet beside the file
	EXPECT_EQ(test_files::read_all(*two), Bytes(pcm.begin() + (long)second, pcm.begin() + (long)third));
	EXPECT_EQ(open_source(tracks[2])->info().artist, "A Guest");

	// A sheet beside the file is the one that counts: somebody can have corrected it.
	put(dir / "album.cue", "FILE \"album.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"Corrected One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Corrected Two\"\nINDEX 01 00:03:00\n");
	const std::vector<TrackRef> corrected = expand_path((dir / "album.flac").generic_string());
	ASSERT_EQ(corrected.size(), 2u);
	EXPECT_DOUBLE_EQ(corrected[1].from, 3.0);
	EXPECT_EQ(open_source(corrected[1])->info().title, "Corrected Two");

	// Files without one, and a tag that is no sheet.
	put(dir / "plain.flac", test_files::flac_verbatim(2, 44100, pcm));
	EXPECT_FALSE(read_embedded_cue((dir / "plain.flac").generic_string(), sheet));
	EXPECT_EQ(expand_path((dir / "plain.flac").generic_string()).size(), 1u);
	put(dir / "odd.flac", test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments({{"CUESHEET", "this is not a sheet"}})));
	EXPECT_FALSE(read_embedded_cue((dir / "odd.flac").generic_string(), sheet));
	EXPECT_EQ(expand_path((dir / "odd.flac").generic_string()).size(), 1u);
	// One track only: the file is that track, whole.
	put(dir / "single.flac", test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4,
	                                                      test_files::vorbis_comments({{"CUESHEET", "FILE \"x.wav\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"}})));
	const std::vector<TrackRef> single = expand_path((dir / "single.flac").generic_string());
	ASSERT_EQ(single.size(), 1u);
	EXPECT_EQ(single[0].subtrack, -1);
	EXPECT_FALSE(read_embedded_cue((dir / "not-there.flac").generic_string(), sheet));
}

// The parts of a file, played one after the other, are the file: to the sample, in one stream.
TEST(Cue, ThePartsOfAFileAreTheFile) {
	const fs::path dir = folder("cue-plays");
	const Bytes pcm = album_audio();
	put(dir / "album.flac", test_files::flac_verbatim(2, 44100, pcm));
	put(dir / "album.cue", kSheet);
	const std::vector<TrackRef> tracks = expand_path((dir / "album.cue").generic_string());
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_EQ(tracks[1].path, (dir / "album.flac").generic_string());
	EXPECT_EQ(tracks[1].subtrack, 1);
	EXPECT_DOUBLE_EQ(tracks[1].from, 2.0);
	// The audio file itself, named instead of its sheet, is the same three tracks.
	EXPECT_EQ(expand_path((dir / "album.flac").generic_string()).size(), 3u);

	const size_t second = 2 * 44100 * 4, third = (size_t)(4 * 44100 + 37 * 588) * 4;
	// Each part by itself: its length, its samples, what the sheet says about it.
	auto one = open_source(tracks[0]);
	EXPECT_NEAR(one->duration(), 2.0, 1e-9);
	EXPECT_EQ(one->info().title, "First Song");
	EXPECT_EQ(one->info().artist, "The Two of Them");
	EXPECT_EQ(one->info().album, "Greatest Hits");
	EXPECT_EQ(one->info().track_number, 1u);
	EXPECT_EQ(test_files::read_all(*one), Bytes(pcm.begin(), pcm.begin() + (long)second));
	auto two = open_source(tracks[1]);
	EXPECT_NEAR(two->duration(), 2.0 + 37 / 75.0, 1e-9);
	EXPECT_EQ(test_files::read_all(*two), Bytes(pcm.begin() + (long)second, pcm.begin() + (long)third));
	auto three = open_source(tracks[2]);
	EXPECT_EQ(three->info().artist, "A Guest");
	EXPECT_NEAR(three->duration(), 6.0 - 4.0 - 37 / 75.0, 1e-6);
	EXPECT_EQ(test_files::read_all(*three), Bytes(pcm.begin() + (long)third, pcm.end()));
	// Going to a place in a part is going to that place of the part, and it still ends where it ends.
	ASSERT_TRUE(two->seek(1.0));
	EXPECT_EQ(test_files::read_all(*two), Bytes(pcm.begin() + (long)(second + 44100 * 4), pcm.begin() + (long)third));
	ASSERT_TRUE(two->seek(0));
	EXPECT_EQ(test_files::read_all(*two).size(), third - second);

	// Played as a queue: one stream, nothing between the tracks, each announced.
	auto out = std::make_shared<fake::State>();
	Player player(std::make_unique<fake::Output>(out));
	std::vector<std::string> titles;
	PlayerEvents on;
	on.on_track = [&](const NowPlaying& np) { titles.push_back(np.info.title); };
	player.set_events(std::move(on));
	player.run(tracks);
	const auto streams = out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].heard, pcm);
	EXPECT_EQ(titles, (std::vector<std::string>{"First Song", "Second \\ Song", "Third Song"}));

	// A part that begins behind the end of the file cannot be played, and says so.
	TrackRef beyond = tracks[2];
	beyond.from = 60;
	beyond.to = 0;
	try {
		auto source = open_source(beyond);
		EXPECT_EQ(test_files::read_all(*source).size(), 0u);
	} catch (const SourceError&) {
	}
}

// The library's reader (and so the scanner, and music handed over to the app) makes the same
// tracks: of FLAC's block, of chapters, and of a sheet beside a file the tag reader does not know
// (Wave64: the decoder describes it).
TEST(Cue, TheLibrarysReaderMakesTheSameTracks) {
	const fs::path dir = folder("cue-probe");
	const Bytes pcm = album_audio();
	Bytes f = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments({{"ALBUM", "The Image"}, {"ARTIST", "Somebody"}}));
	const Bytes cue = test_files::flac_cue_block({{0, 1, "USABC7200001", true, false, {{0, 1}}}, {2 * 44100, 2, "", true, false, {{0, 1}}}, {6 * 44100, 170, "", true, false, {}}});
	Bytes block = {5, (uint8_t)(cue.size() >> 16), (uint8_t)(cue.size() >> 8), (uint8_t)cue.size()};
	block.insert(block.end(), cue.begin(), cue.end());
	f.insert(f.begin() + 42, block.begin(), block.end());
	put(dir / "disc.flac", f);
	FileRecord image = probe_file((dir / "disc.flac").generic_string());
	ASSERT_EQ(image.tracks.size(), 2u) << image.problem;
	EXPECT_EQ(image.tracks[0].isrc, "USABC7200001");
	EXPECT_EQ(image.tracks[0].tags.title, "");
	EXPECT_EQ(image.tracks[1].tags.album, "The Image");
	EXPECT_EQ(image.tracks[1].tags.track, 2);
	EXPECT_DOUBLE_EQ(image.tracks[1].from, 2.0);
	EXPECT_NEAR(image.tracks[1].audio.seconds, 4.0, 1e-9);

	const std::string book = (dir / "book.mka").generic_string();
	write_chaptered(book, 610, {{0, "Opening", ""}, {200.5, "The Middle", "Someone"}, {400, "The End", ""}});
	FileRecord chapters = probe_file(book);
	ASSERT_EQ(chapters.tracks.size(), 3u) << chapters.problem;
	EXPECT_EQ(chapters.tracks[1].tags.title, "The Middle");
	EXPECT_EQ(chapters.tracks[1].tags.artists, std::vector<std::string>{"Someone"});
	EXPECT_DOUBLE_EQ(chapters.tracks[2].from, 400);
	EXPECT_NEAR(chapters.tracks[2].audio.seconds, 210, 0.01);

	put(dir / "album.w64", test_files::wave64(2, 44100, 16, pcm));
	std::string sheet = kSheet;
	sheet.replace(sheet.find("album.flac"), 10, "album.w64");
	put(dir / "album.cue", sheet);
	FileRecord decoded = probe_file((dir / "album.w64").generic_string());
	ASSERT_EQ(decoded.tracks.size(), 3u) << decoded.problem;
	EXPECT_EQ(decoded.tracks[0].audio.format, "Wave64");
	EXPECT_EQ(decoded.tracks[2].tags.title, "Third Song");
	EXPECT_EQ(decoded.tracks[1].isrc, "");
	EXPECT_EQ(decoded.tracks[0].isrc, "USABC7200001");
	EXPECT_EQ(expand_path((dir / "album.w64").generic_string()).size(), 3u);
}

// The tracks of a sheet in one DSD file, each cut at a seventy-fifth of a second: every part is the file's bytes
// from its place on, whichever way the seconds of a sheet are rounded. (One cut in seventeen came out a frame early.)
TEST(Cue, ThePartsOfADsdFileMeetToTheByte) {
	constexpr size_t frame = 2 * 2822400 / 8 / 75, frames = 75 * 12;
	Bytes dsd(frame * frames);
	uint32_t x = 5;
	for (uint8_t& b : dsd) b = (uint8_t)((x = x * 1664525u + 1013904223u) >> 24);
	for (const std::string& file : {test_files::write_file("parts.dff", test_files::dsdiff_plain(2, dsd)), test_files::write_file("parts.dsf", test_files::dsf(2, dsd))})
		for (size_t from = 1; from + 1 < frames; ++from) {
			TrackRef part{file};
			part.subtrack = 1;
			// As a sheet gives it: minutes, seconds and frames.
			part.from = (double)(from / 75) + (double)(from % 75) / 75.0;
			part.to = (double)((from + 1) / 75) + (double)((from + 1) % 75) / 75.0;
			const Bytes got = test_files::read_all(*open_source(part));
			ASSERT_EQ(got.size(), frame) << file << " " << from;
			ASSERT_TRUE(std::equal(got.begin(), got.end(), dsd.begin() + (long)(from * frame))) << file << " from frame " << from;
		}
}
