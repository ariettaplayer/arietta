// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Real-file checks against the user's library (skipped when the files are not present).
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "engine/source.h"
#include "engine/dst_decoder.h"
#include "sacd_disc.h"
#include "sacd_dsdiff.h"
#include "sacd_media.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {
// Paths come from the environment so the repo carries no personal files, e.g.
//   ARIETTA_TEST_DFF=/music/x.dff ARIETTA_TEST_ISO=/music/disc.iso ./build/arietta-tests
std::string env_file(const char* var) {
	const char* v = std::getenv(var);
	if (!v || !*v) return {};
	std::error_code ec;
	return fs::is_regular_file(v, ec) ? std::string(v) : std::string();
}

// Decode ~3 s and check we get DSD data of the right size.
void expect_dsd_plays(const TrackRef& ref, uint32_t channels) {
	auto src = open_source(ref);
	ASSERT_EQ(src->format().kind, SampleKind::DSD);
	EXPECT_EQ(src->format().rate, 2822400u);
	EXPECT_EQ(src->format().channels, channels);
	EXPECT_GT(src->duration(), 10.0);
	std::vector<uint8_t> buf(64 * 1024);
	uint64_t total = 0;
	const uint64_t want = (uint64_t)(3.0 * 2822400 / 8 * channels);
	while (total < want) {
		size_t n = src->read(buf.data(), buf.size());
		ASSERT_GT(n, 0u) << "ended early";
		total += n;
	}
	ASSERT_TRUE(src->seek(src->duration() / 2));
	EXPECT_GT(src->read(buf.data(), buf.size()), 0u);
}
}  // namespace

TEST(RealFiles, DstDsdiff) {
	auto p = env_file("ARIETTA_TEST_DFF");   // a DST-compressed stereo DSDIFF file
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_DFF";
	auto t = expand_path(p);
	ASSERT_EQ(t.size(), 1u);
	expect_dsd_plays(t[0], 2);
	auto src = open_source(t[0]);
	EXPECT_EQ(src->codec(), "DSDIFF (DST)");
	// Where the file keeps a checksum beside each frame, every one agrees with what the frame
	// decodes to (the reader finds them, the decoder checks them; nothing may count as damaged).
	sacd_media_file_t media;
	ASSERT_TRUE(media.open(p.c_str()));
	sacd_dsdiff_t reader;
	ASSERT_TRUE(reader.open(&media, MODE_SINGLE_TRACK));
	ASSERT_TRUE(reader.select_track(0));
	DstDecoder decoder(reader.get_channels(), reader.get_samplerate() / 8 / 75);
	std::vector<uint8_t> frame(1 << 16), dsd;
	uint64_t frames = 0, with_crc = 0;
	for (;;) {
		size_t size = frame.size();
		frame_type_e type = FRAME_INVALID;
		if (!reader.read_frame(frame.data(), &size, &type)) break;
		uint32_t crc = 0;
		const bool has = reader.get_frame_crc(crc);
		decoder.push(std::vector<uint8_t>(frame.begin(), frame.begin() + (long)size), has ? std::optional<uint32_t>(crc) : std::nullopt);
		++frames;
		with_crc += has;
		while (decoder.pending() >= decoder.depth() && decoder.pop(dsd)) {}
	}
	while (decoder.pop(dsd)) {}
	EXPECT_GT(frames, 0u);
	EXPECT_EQ(decoder.checksums_agreed(), with_crc);
	EXPECT_EQ(decoder.checksums_failed(), 0u);
	EXPECT_EQ(decoder.damaged_frames(), 0u);
	std::printf("             %llu frames, %llu of them with a checksum, every checksum agrees\n", (unsigned long long)frames, (unsigned long long)with_crc);
}

TEST(RealFiles, StandardIso) {
	auto p = env_file("ARIETTA_TEST_ISO");   // a standard SACD ISO with >= 5 stereo tracks
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_ISO";
	auto t = expand_path(p);
	ASSERT_GE(t.size(), 5u);
	expect_dsd_plays(t[1], 2);
}

TEST(RealFiles, OffsetIso) {  // Master TOC at sector 510 + 65536
	auto p = env_file("ARIETTA_TEST_OFFSET_ISO");   // an SACD ISO with 65536 extra sectors in front
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_OFFSET_ISO";
	auto t = expand_path(p);
	ASSERT_GE(t.size(), 3u);
	expect_dsd_plays(t[2], 2);
}

// On a real disc: the tracks read one after the other give every frame of the area from the start
// of the first track to the end, once each, and no track is cut inside a frame. (The player used to
// skip the audio between tracks, or not, depending on a flag it never set.)
void expect_tracks_cover_the_area(const std::string& path) {
	sacd_media_file_t media;
	ASSERT_TRUE(media.open(path.c_str()));
	sacd_disc_t disc;
	ASSERT_TRUE(disc.open(&media, MODE_MULTI_TRACK));
	const area_id_e area = disc.get_tracks(AREA_TWOCH) ? AREA_TWOCH : AREA_MULCH;
	const uint32_t tracks = disc.get_tracks(area);
	ASSERT_GT(tracks, 0u);
	disc.select_area(area);
	const size_t full = (size_t)4704 * disc.get_channels();
	// Some image files end before the disc does. Reading then stops at the end of the file.
	bool cut_short = false;
	const auto frame_hashes = [&] {
		std::vector<uint64_t> hashes;
		std::vector<uint8_t> buf(full + 16);
		for (;;) {
			size_t size = buf.size();
			frame_type_e type = FRAME_INVALID;
			if (!disc.read_frame(buf.data(), &size, &type)) break;
			if (type == FRAME_INVALID) {
				EXPECT_GT(disc.get_offset(), (uint64_t)media.get_size()) << "an unreadable frame inside the file";
				cut_short = true;
				break;
			}
			if (type == FRAME_DSD) EXPECT_EQ(size, full);
			uint64_t h = 1469598103934665603ull;   // FNV-1a
			for (size_t i = 0; i < size; ++i) h = (h ^ buf[i]) * 1099511628211ull;
			hashes.push_back(h ^ size);
		}
		return hashes;
	};
	ASSERT_TRUE(disc.select_whole_area(area));
	const std::vector<uint64_t> whole = frame_hashes();
	ASSERT_GT(whole.size(), 75u * 60);
	std::vector<uint64_t> by_track;
	double listed = 0;
	const bool whole_cut_short = cut_short;
	cut_short = false;
	for (uint32_t t = 0; t < tracks && !cut_short; ++t) {
		ASSERT_TRUE(disc.select_track(t, area, 0));
		listed += disc.get_duration(t);
		const auto part = frame_hashes();
		// what a track holds matches the length the player shows for it (to within a few frames)
		if (!cut_short) EXPECT_NEAR((double)part.size() / 75, disc.get_duration(t), 0.1) << "track " << t + 1;
		by_track.insert(by_track.end(), part.begin(), part.end());
	}
	EXPECT_EQ(cut_short, whole_cut_short);
	EXPECT_EQ(by_track.size(), whole.size());
	EXPECT_TRUE(by_track == whole) << "tracks in order differ from the area read in one go";
	if (!cut_short) EXPECT_NEAR(listed, whole.size() / 75.0, 0.1);
	if (cut_short) std::printf("             note: this image file ends before the disc does; compared up to the end of the file\n");
}

TEST(RealFiles, IsoTracksCoverTheAreaExactly) {
	auto p = env_file("ARIETTA_TEST_ISO");
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_ISO";
	expect_tracks_cover_the_area(p);
}

TEST(RealFiles, OffsetIsoTracksCoverTheAreaExactly) {
	auto p = env_file("ARIETTA_TEST_OFFSET_ISO");
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_OFFSET_ISO";
	expect_tracks_cover_the_area(p);
}

// A seek into the second track of a disc image lands on the byte a straight read has at that time
// (by the sectors' time codes; with DST it used to land by position: on a real disc, a
// seek to 42 s landed at 43.08 s, and the time shown stayed that far off to the end of the track).
// ARIETTA_TEST_DST_ISO: an image whose stereo area is DST (optional; the other two are plain on
// the images first tried).
TEST(RealFiles, ASeekInADiscImageLandsWhereAStraightReadIs) {
	int tried = 0;
	for (const char* var : {"ARIETTA_TEST_ISO", "ARIETTA_TEST_OFFSET_ISO", "ARIETTA_TEST_DST_ISO"}) {
		const auto p = env_file(var);
		if (p.empty()) continue;
		++tried;
		const auto tracks = expand_path(p);
		ASSERT_GE(tracks.size(), 2u) << var;
		auto straight = open_source(tracks[1]);
		const size_t per_second = (size_t)straight->format().rate / 8 * straight->format().channels;
		const double length = std::min(straight->duration(), 45.0);
		std::vector<uint8_t> track((size_t)(length * per_second) / straight->format().channels * straight->format().channels);
		size_t have = 0;
		while (have < track.size()) {
			const size_t n = straight->read(track.data() + have, track.size() - have);
			ASSERT_GT(n, 0u) << var << " ended early";
			have += n;
		}
		auto src = open_source(tracks[1]);
		for (double at : {length - 3.0, 10.37, 1.0, length / 2 + 0.004}) {
			ASSERT_TRUE(src->seek(at)) << var;
			const double frames = std::floor(at * 75);
			const size_t per_frame = per_second / 75, channels = straight->format().channels;
			const size_t from = (size_t)frames * per_frame + (size_t)((at * 75 - frames) * (per_frame / channels)) * channels;
			std::vector<uint8_t> got(per_second * 2);
			size_t n = 0;
			while (n < got.size()) {
				const size_t r = src->read(got.data() + n, got.size() - n);
				ASSERT_GT(r, 0u) << var;
				n += r;
			}
			ASSERT_LE(from + got.size(), track.size());
			EXPECT_TRUE(std::equal(got.begin(), got.end(), track.begin() + (long)from)) << var << ": seek to " << at << " (" << src->codec() << ")";
		}
		std::printf("             %s: %s, every seek on the byte\n", var, src->codec().c_str());
	}
	if (!tried) GTEST_SKIP() << "set ARIETTA_TEST_ISO, ARIETTA_TEST_OFFSET_ISO or ARIETTA_TEST_DST_ISO";
}

TEST(RealFiles, Dsf) {
	auto p = env_file("ARIETTA_TEST_DSF");
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_DSF";
	expect_dsd_plays(expand_path(p)[0], 2);
}

TEST(RealFiles, Flac) {
	auto p = env_file("ARIETTA_TEST_FLAC");
	if (p.empty()) GTEST_SKIP() << "set ARIETTA_TEST_FLAC";
	auto src = open_source(expand_path(p)[0]);
	EXPECT_EQ(src->format().kind, SampleKind::PCM);
	EXPECT_EQ(src->codec(), "FLAC");
	EXPECT_GT(src->format().rate, 0u);
	std::vector<uint8_t> buf(64 * 1024);
	EXPECT_EQ(src->read(buf.data(), buf.size()), buf.size() - buf.size() % src->format().frame_bytes());
}
