// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SACD disc images built by the tests (see sacd_test_image.h): how tracks are cut out of an area,
// damaged sectors, the image variant with extra sectors in front, and DST-compressed areas.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>

#include "dst_test_encoder.h"
#include "engine/sacd_source.h"
#include "engine/source.h"
#include "sacd_disc.h"
#include "sacd_media.h"
#include "sacd_test_image.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

constexpr unsigned kPerChannel = 4704;

// The layout every test disc uses: 2 frames of lead-in, then
//   track 1: 10 frames, followed by a pause of 3 frames
//   track 2: 10 frames, followed by a pause of 1 frame
//   track 3: 15 frames, to the end of the area
// Arietta plays a pause as the end of the track before it, so the tracks must come out as
// frames [2,15), [15,26) and [26,41).
const std::vector<sacd_test::Track> kTracks = {{2, 10, "Alpha"}, {15, 10, "Beta"}, {26, 15, "Gamma"}};
const unsigned kFrames = 41;
const unsigned kPlayed[4] = {2, 15, 26, 41};

// DSD for frame i: different in every frame and at every position.
Bytes frame_dsd(unsigned i, unsigned channels) {
	Bytes v((size_t)kPerChannel * channels);
	for (size_t k = 0; k < v.size(); ++k) v[k] = (uint8_t)(i * 37 + k * 11 + (k >> 8) * 3 + 1);
	return v;
}

struct Disc {
	sacd_test::Image image;
	std::vector<Bytes> dsd;   // per frame, as it should be played
	unsigned channels;
	Bytes played(unsigned from, unsigned to) const {
		Bytes all;
		for (unsigned i = from; i < to; ++i) all.insert(all.end(), dsd[i].begin(), dsd[i].end());
		return all;
	}
};

Disc plain_disc(const std::string& name, unsigned channels = 2, uint64_t sectors_in_front = 0) {
	Disc d;
	d.channels = channels;
	sacd_test::ImageSpec spec;
	spec.channels = channels;
	spec.tracks = kTracks;
	spec.sectors_in_front = sectors_in_front;
	for (unsigned i = 0; i < kFrames; ++i) {
		d.dsd.push_back(frame_dsd(i, channels));
		spec.frames.push_back(d.dsd.back());
	}
	d.image = sacd_test::write_image(name, spec);
	return d;
}

void expect_tracks_as_designed(const Disc& d, const char* codec) {
	const auto tracks = expand_path(d.image.path);
	ASSERT_EQ(tracks.size(), 3u);
	for (unsigned t = 0; t < 3; ++t) {
		auto src = open_source(tracks[t]);
		EXPECT_EQ(src->codec(), codec);
		EXPECT_EQ(src->format().kind, SampleKind::DSD);
		EXPECT_EQ(src->format().rate, 2822400u);
		EXPECT_EQ(src->format().channels, d.channels);
		EXPECT_NEAR(src->duration(), (kPlayed[t + 1] - kPlayed[t]) / 75.0, 1e-9) << "track " << t + 1;
		EXPECT_NE(src->info().title.find(kTracks[t].title), std::string::npos) << src->info().title;
		EXPECT_EQ(src->info().artist, "Test Artist");
		EXPECT_EQ(src->info().track_number, t + 1);
		EXPECT_EQ(test_files::read_all(*src, 7000), d.played(kPlayed[t], kPlayed[t + 1])) << "track " << t + 1;
		EXPECT_EQ(src->damaged_frames(), 0u);
	}
}

}  // namespace

// The decision this guards: played in order, the tracks give the whole area from the start of the
// first track, with nothing left out and nothing twice; the audio between tracks belongs to the
// track before it; the lead-in before the first track is not played.
TEST(SacdIso, TracksCoverTheAreaWithoutGapOrRepeat) {
	expect_tracks_as_designed(plain_disc("plain.iso"), "SACD ISO (DSD)");
}

TEST(SacdIso, ImageWithExtraSectorsInFront) {
	expect_tracks_as_designed(plain_disc("offset.iso", 2, 65536), "SACD ISO (DSD)");
}

TEST(SacdIso, MultichannelArea) {
	const Disc d = plain_disc("six.iso", 6);
	expect_tracks_as_designed(d, "SACD ISO (DSD)");
	EXPECT_EQ(expand_path(d.image.path, true).size(), 3u);
	EXPECT_EQ(expand_path(d.image.path, true)[0].area, TrackRef::Area::Multichannel);
}

// The same result must come out whatever happened to be in memory before: the reader used to read
// a flag it never set.
TEST(SacdIso, TrackLayoutDoesNotDependOnOldMemoryContents) {
	const Disc d = plain_disc("stable.iso");
	sacd_media_file_t media;
	ASSERT_TRUE(media.open(d.image.path.c_str()));
	for (uint8_t fill : {0x00, 0xFF, 0x5A}) {
		alignas(sacd_disc_t) static unsigned char storage[sizeof(sacd_disc_t)];
		std::memset(storage, fill, sizeof storage);
		sacd_disc_t* disc = new (storage) sacd_disc_t;
		ASSERT_TRUE(disc->open(&media, MODE_MULTI_TRACK));
		disc->select_area(AREA_TWOCH);
		ASSERT_TRUE(disc->select_track(0, AREA_TWOCH, 0));
		EXPECT_NEAR(disc->get_duration(0), 13 / 75.0, 1e-9) << "fill " << (int)fill;
		unsigned frames = 0;
		Bytes buf(9408);
		for (;;) {
			size_t size = buf.size();
			frame_type_e type = FRAME_INVALID;
			if (!disc->read_frame(buf.data(), &size, &type)) break;
			++frames;
		}
		EXPECT_EQ(frames, 13u) << "fill " << (int)fill;
		disc->close();
		disc->~sacd_disc_t();
	}
}

// Reading the whole area in one go gives the same frames as reading track after track.
TEST(SacdIso, WholeAreaEqualsTheTracksInOrder) {
	const Disc d = plain_disc("whole.iso");
	sacd_media_file_t media;
	ASSERT_TRUE(media.open(d.image.path.c_str()));
	sacd_disc_t disc;
	ASSERT_TRUE(disc.open(&media, MODE_MULTI_TRACK));
	disc.select_area(AREA_TWOCH);
	const auto read_frames = [&] {
		Bytes all, buf(9408);
		for (;;) {
			size_t size = buf.size();
			frame_type_e type = FRAME_INVALID;
			if (!disc.read_frame(buf.data(), &size, &type)) break;
			EXPECT_EQ(type, FRAME_DSD);
			all.insert(all.end(), buf.begin(), buf.begin() + (long)size);
		}
		return all;
	};
	ASSERT_TRUE(disc.select_whole_area(AREA_TWOCH));
	const Bytes whole = read_frames();
	Bytes by_track;
	for (unsigned t = 0; t < 3; ++t) {
		ASSERT_TRUE(disc.select_track(t, AREA_TWOCH, 0));
		const Bytes part = read_frames();
		by_track.insert(by_track.end(), part.begin(), part.end());
	}
	EXPECT_EQ(whole, d.played(2, kFrames));
	EXPECT_EQ(by_track, whole);
}

namespace {

// Where in a track's bytes a seek to `at` seconds lands: the frame that holds the time, and in it
// the byte of that time (whole bytes of each channel).
size_t place_of(double at, unsigned channels) {
	const double frames = std::floor(at * 75);
	return (size_t)frames * kPerChannel * channels + (size_t)((at * 75 - frames) * kPerChannel) * channels;
}

// After each seek, what comes is what a straight read of the track has from that place on.
void expect_seeks_exact(const TrackRef& ref, const std::vector<double>& places, const std::string& what) {
	auto straight = open_source(ref);
	const unsigned channels = straight->format().channels;
	const Bytes track = test_files::read_all(*straight, 6000);
	auto src = open_source(ref);
	for (double at : places) {
		ASSERT_TRUE(src->seek(at)) << what << ", seek to " << at;
		const Bytes rest = test_files::read_all(*src, 5000);
		const size_t from = std::min(place_of(at, channels), track.size());
		ASSERT_EQ(rest.size(), track.size() - from) << what << ", seek to " << at;
		EXPECT_TRUE(rest == Bytes(track.begin() + (long)from, track.end())) << what << ", seek to " << at;
	}
}

}  // namespace

// A seek lands on the byte of the time asked for, however often and wherever one seeks.
TEST(SacdIso, ASeekLandsOnTheByteOfTheTimeAskedFor) {
	const Disc d = plain_disc("seek.iso");
	const auto tracks = expand_path(d.image.path);
	expect_seeks_exact(tracks[2], {0.1, 0.0, 0.15, 0.05 + 1.0 / 75 / 3, 14.5 / 75, 15.0 / 75, 1.0, 0.0001}, "plain");
	expect_seeks_exact(tracks[0], {9.99 / 75, 0.02}, "plain, first track");
	const Disc six = plain_disc("seek6.iso", 6);
	expect_seeks_exact(expand_path(six.image.path)[1], {0.07, 3.3 / 75}, "six channels");
}

// A disc of DST, whose frames are of every size: a few hundred bytes for near silence, a whole
// frame for noise (stored as it is). Going by the position in the track, a seek landed frames away
// from the time asked for here, and the time shown stayed that far off to the end of the track;
// the sectors' time codes say where each frame is.
TEST(SacdIso, ASeekInDstFindsTheFrameByTheSectorsTimeCodes) {
	const unsigned ch = 2;
	const size_t frame = (size_t)kPerChannel * ch;
	sacd_test::ImageSpec spec;
	spec.channels = ch;
	spec.dst = true;
	const unsigned frames = 450;
	spec.tracks = {{2, 300, "Long"}, {302, 148, "After"}};
	dst_test::FrameParams fp;
	fp.channels = ch;
	fp.bytes_per_channel = kPerChannel;
	fp.filters = {{0, 0, 0, 0, 0, 0, 0, 100}};
	fp.probabilities = {{120, 70, 30, 10, 4, 2, 1, 1, 1, 1, 1, 1, 1}};
	std::mt19937 rng(7);
	std::vector<Bytes> dsd;
	for (unsigned i = 0; i < frames; ++i) {
		Bytes f(frame);
		// The first track: near silence for two thirds of it, then noise; the second the other way round.
		const bool noise = (i >= 202 && i < 302) || (i >= 302 && i < 340);
		if (noise) {
			for (auto& b : f) b = (uint8_t)rng();
			spec.frames.push_back(dst_test::stored_frame(f.data(), frame));
		} else {
			for (size_t k = 0; k < frame; ++k) f[k] = rng() % 3000 == 0 ? (uint8_t)rng() : (uint8_t)(0x30 + i % 7);
			spec.frames.push_back(dst_test::encode_frame(fp, f.data()));
		}
		dsd.push_back(std::move(f));
	}
	const sacd_test::Image image = sacd_test::write_image("dst-seek.iso", spec);
	const auto tracks = expand_path(image.path);
	ASSERT_EQ(tracks.size(), 2u);
	// The time codes are what the test says they are: a quarter of the way into the first track's
	// time is not a quarter of the way into its sectors.
	{
		const double quarter = (double)(image.first_sector[2 + 75] - image.first_sector[2]) / (image.first_sector[302] - image.first_sector[2]);
		ASSERT_LT(quarter, 0.1) << "the test needs frames of very different sizes";
	}
	expect_seeks_exact(tracks[0], {1.0, 0.5, 3.2, 2.6667, 1.0 / 75, 0.0, 3.99, 2.0 + 0.5 / 75, 4.5}, "DST, first track");
	expect_seeks_exact(tracks[1], {0.25, 1.9, 0.001, 0.6}, "DST, second track");
}

// A destroyed sector in the middle of a track: the player must not crash, must not treat the garbage
// as DST (the garbage sector claims to be DST), plays silence for it, and carries on behind it.
TEST(SacdIso, DamagedSectorGivesSilenceAndIsCounted) {
	const Disc d = plain_disc("damaged.iso");
	const size_t frame = (size_t)kPerChannel * 2;
	// a sector well inside frame 19 (track 2 is frames 15..25)
	const uint32_t bad = d.image.first_sector[19] + 2;
	ASSERT_LT(bad, d.image.last_sector[19]);
	// Three kinds of garbage: all ones, all zeros, and a sector that starts a "DST" frame.
	for (int value : {0xFF, 0x00, -1}) {
		Bytes sector(SACD_LSN_SIZE, (uint8_t)value);
		if (value < 0) {
			std::fill(sector.begin(), sector.end(), 0x3C);
			audio_frame_header_t h{};
			h.dst_encoded = 1;
			h.frame_info_count = 1;
			h.packet_info_count = 1;
			std::memcpy(sector.data(), &h, 1);
			sector[1] = (uint8_t)(0x80 | (DATA_TYPE_AUDIO << 3));   // a frame starts here ...
			sector[2] = 100;                                        // ... with 100 bytes in this sector
		}
		sacd_test::smash_sector(d.image, bad, sector);
		const auto tracks = expand_path(d.image.path);
		ASSERT_EQ(tracks.size(), 3u);
		auto src = open_source(tracks[1]);
		const Bytes out = test_files::read_all(*src);
		const Bytes good = d.played(15, 26);
		ASSERT_EQ(out.size() % frame, 0u) << "value " << value;
		ASSERT_GE(out.size(), frame * 9);
		ASSERT_LE(out.size(), good.size() + frame * 2);
		// untouched before the damage ...
		EXPECT_TRUE(std::equal(good.begin(), good.begin() + (long)(frame * 4), out.begin())) << "value " << value;
		// ... and behind it, up to the end of the track
		EXPECT_TRUE(std::equal(good.end() - (long)(frame * 5), good.end(), out.end() - (long)(frame * 5))) << "value " << value;
		// what replaced the lost frame is silence, not the garbage
		const Bytes silence(frame, 0x69);
		EXPECT_NE(std::search(out.begin(), out.end(), silence.begin(), silence.end()), out.end()) << "value " << value;
		EXPECT_GT(src->damaged_frames(), 0u);
		// the other tracks are not affected
		auto third = open_source(tracks[2]);
		EXPECT_EQ(test_files::read_all(*third), d.played(26, 41));
		EXPECT_EQ(third->damaged_frames(), 0u);
	}
}

namespace {

// A file with places that cannot be read: reading stops there and stays there, as it does on a disk
// with a bad spot.
struct BadMedia final : sacd_media_file_t {
	std::vector<std::pair<int64_t, int64_t>> bad;    // bytes from, to
	unsigned asked = 0;
	size_t read(void* data, size_t size) override {
		const int64_t at = get_position();
		for (const auto& [from, to] : bad) {
			if (at >= from && at < to) {
				++asked;
				return 0;
			}
			if (at < from && at + (int64_t)size > from) size = (size_t)(from - at);
		}
		return sacd_media_file_t::read(data, size);
	}
};

// A frame that says which it is, as the reader hands it out: its number, or -1 for silence.
Bytes numbered(unsigned i, size_t size) {
	Bytes f(size, (uint8_t)(i * 37 + 1));
	for (int b = 0; b < 4; ++b) f[(size_t)b] = (uint8_t)(i >> (8 * b));
	return f;
}

struct Given {
	std::vector<int> frames;
	unsigned asked = 0;
};

// Every frame the reader gives of a track (from a place in it, where that is not 0), each with room for so
// many bytes.
Given give(const std::string& path, unsigned track, const std::vector<std::pair<int64_t, int64_t>>& bad, const std::vector<Bytes>& frames, double from = 0, size_t room = 70000) {
	const area_id_e area = path.find("six") == std::string::npos ? AREA_TWOCH : AREA_MULCH;
	Given g;
	BadMedia media;
	EXPECT_TRUE(media.open(path.c_str()));
	sacd_disc_t reader;
	EXPECT_TRUE(reader.open(&media, MODE_MULTI_TRACK));
	reader.select_area(area);
	EXPECT_TRUE(reader.select_track(track, area));
	media.bad = bad;
	if (from > 0) {
		EXPECT_TRUE(reader.seek(from));
	}
	media.asked = 0;
	Bytes buffer(room);
	for (unsigned rounds = 0; rounds < 100000; ++rounds) {
		size_t size = buffer.size();
		frame_type_e type = FRAME_INVALID;
		if (!reader.read_frame(buffer.data(), &size, &type)) break;
		const unsigned i = type == FRAME_INVALID || size < 4 ? UINT32_MAX : (unsigned)(buffer[0] | buffer[1] << 8 | buffer[2] << 16 | buffer[3] << 24);
		const bool whole = i < frames.size() && size == frames[i].size() && std::equal(frames[i].begin(), frames[i].end(), buffer.begin());
		g.frames.push_back(whole ? (int)i : -1);
	}
	g.asked = media.asked;
	reader.close();
	return g;
}

}  // namespace

// What cannot be read of an image (a disk with a bad spot) costs the frames that lie there and no more:
// each is a silent one, asked for once, and all that lies behind comes at its own time, to the track's
// end. Until 2026-12-24 the reader stayed at the bad place, so the rest of the track was silence and the
// place was asked for again for each of its sectors. Bad stretches of any length at any place, in
// plain areas and in DST areas, whose frames are of any size.
TEST(SacdIso, WhatCannotBeReadCostsTheFramesThatLieThere) {
	std::mt19937 rng(11);
	const auto n = [&](unsigned lo, unsigned hi) { return lo + rng() % (hi - lo + 1); };
	for (unsigned round = 0; round < 60; ++round) {
		const bool dst = round % 2 == 1;
		sacd_test::ImageSpec spec;
		spec.channels = round % 4 >= 2 ? 6 : 2;
		spec.dst = dst;
		const size_t plain = (size_t)kPerChannel * spec.channels;
		const unsigned first = n(150, 400), second = n(60, 150);
		for (unsigned i = 0; i < first + second; ++i) spec.frames.push_back(numbered(i, dst ? n(30, 100) * plain / 100 : plain));
		if (dst && round % 3 == 0)                  // (silence compresses to next to nothing: many frames a sector)
			for (unsigned i = first - 30; i < first + 3; ++i) spec.frames[i].resize(300 + i % 50);
		spec.tracks = {{0, first, "One"}, {first, second, "Two"}};
		const sacd_test::Image image = sacd_test::write_image(spec.channels == 6 ? "unread-six.iso" : "unread.iso", spec);
		const uint32_t from = image.first_sector[0], to = image.last_sector[first - 1];
		const uint32_t length = round % 5 == 0 ? n(20, 200) : n(1, 8);
		const uint32_t at = round % 7 == 0 ? from : round % 7 == 1 ? to - std::min(to - from, length) : from + n(0, to - from);
		const std::vector<std::pair<int64_t, int64_t>> bad{{(int64_t)at * SACD_LSN_SIZE, (int64_t)(at + length) * SACD_LSN_SIZE}};
		SCOPED_TRACE("round " + std::to_string(round) + (dst ? ", DST, " : ", plain, ") + std::to_string(spec.channels) + " channels, " + std::to_string(length) + " sectors at " + std::to_string(at - from) + " of " + std::to_string(to - from));
		const Given whole = give(image.path, 0, {}, spec.frames);
		ASSERT_NEAR((double)whole.frames.size(), (double)first, 7);   // (tiny frames that begin in the next track's first sector are its)
		const Given g = give(image.path, 0, bad, spec.frames);
		EXPECT_LE(g.asked, length) << "each bad sector is asked for once";
		if (at + length < to) {
			EXPECT_EQ(g.frames.size(), whole.frames.size());
		} else {   // the track ends in what cannot be read: it is as long as the disc's list says
			EXPECT_GE(g.frames.size(), whole.frames.size());
			EXPECT_LE(g.frames.size(), std::max<size_t>(whole.frames.size(), first));
		}
		unsigned lost = 0, late = 0;
		for (unsigned i = 0; i < whole.frames.size(); ++i) {
			const bool there = i < g.frames.size() && g.frames[i] == whole.frames[i];
			const bool touched = image.first_sector[i] < at + length && image.last_sector[i] >= at;
			// (A DST frame that ended with the sector before: nothing tells that it was whole.)
			const bool at_the_edge = dst && image.last_sector[i] + 1 == at && image.first_sector[i + 1] >= at;
			if (!there && !touched && !at_the_edge) ++lost;
			if (i < g.frames.size() && g.frames[i] >= 0 && g.frames[i] != whole.frames[i]) ++late;
		}
		EXPECT_EQ(lost, 0u) << "frames that lie elsewhere";
		EXPECT_EQ(late, 0u) << "frames at another time than their own";
		// The next track, unless the place reaches into it, is whole; and a jump behind the place plays on.
		if (at + length < image.first_sector[first]) {
			EXPECT_EQ(give(image.path, 1, bad, spec.frames).frames, give(image.path, 1, {}, spec.frames).frames);
		}
		if (at > from + 40 && at + length + 60 < to) {
			unsigned behind = 0;
			while (image.first_sector[behind] <= at + length + 20) ++behind;
			const Given jumped = give(image.path, 0, bad, spec.frames, (behind + 0.5) / 75.0);
			ASSERT_FALSE(jumped.frames.empty());
			EXPECT_EQ(jumped.frames.front(), (int)behind);
		}
		// Wherever one jumps to, also into the place itself, everything has the time a straight read gives it.
		for (int k = 0; k < 4; ++k) {
			const unsigned place = k < 3 ? n(1, (unsigned)whole.frames.size() - 1) : std::min<unsigned>((unsigned)whole.frames.size() - 1, first * (at - from) / (to - from + 1) + n(1, 20));
			const Given jumped = give(image.path, 0, bad, spec.frames, (place + 0.5) / 75.0);
			unsigned elsewhere = 0;
			for (unsigned i = 0; i < jumped.frames.size(); ++i)
				if (jumped.frames[i] >= 0 && jumped.frames[i] != (int)(place + i)) ++elsewhere;
			EXPECT_EQ(elsewhere, 0u) << "after a jump to frame " << place;
			EXPECT_GE(jumped.frames.size() + 1, g.frames.size() - place) << "after a jump to frame " << place;
			EXPECT_LE(jumped.frames.size(), g.frames.size() - place + 1) << "after a jump to frame " << place;
		}
	}
}

// The same of a sector whose content is gone (a rescued copy has zeros where the disk could not be read):
// the frame that lay there is lost, and one that began there too, but none behind it comes early.
TEST(SacdIso, ASectorOfZerosMovesNothingInTime) {
	sacd_test::ImageSpec spec;
	for (unsigned i = 0; i < 120; ++i) spec.frames.push_back(numbered(i, (size_t)kPerChannel * 2));
	spec.tracks = {{0, 100, "One"}, {100, 20, "Two"}};
	const sacd_test::Image image = sacd_test::write_image("zeros.iso", spec);
	const Given whole = give(image.path, 0, {}, spec.frames);
	for (uint32_t s = image.first_sector[50]; s < image.first_sector[52]; ++s) {
		const sacd_test::Image copy = sacd_test::write_image("zeros.iso", spec);
		sacd_test::smash_sector(copy, s, Bytes(SACD_LSN_SIZE, 0));
		const Given g = give(copy.path, 0, {}, spec.frames);
		ASSERT_EQ(g.frames.size(), whole.frames.size()) << s;
		for (unsigned i = 0; i < whole.frames.size(); ++i) {
			if (image.first_sector[i] <= s && image.last_sector[i] >= s) continue;
			EXPECT_EQ(g.frames[i], whole.frames[i]) << "frame " << i << ", sector " << s;
		}
	}
}

// Nor does anything else that is not the disc's (another file's data in a damaged copy, zeros among it, the
// first sectors of a track): what passes for a sector of packets is told by its numbers. Before, one such
// sector in four moved all that followed by a frame or more, and 64 of them nearly always.
TEST(SacdIso, GarbageMovesNothingInTime) {
	std::mt19937 rng(17);
	const auto n = [&](unsigned lo, unsigned hi) { return lo + rng() % (hi - lo + 1); };
	const unsigned lengths[] = {1, 1, 2, 8, 64};
	for (unsigned round = 0; round < 160; ++round) {
		const bool dst = round % 2 == 1;
		sacd_test::ImageSpec spec;
		spec.channels = round % 4 >= 2 ? 6 : 2;
		spec.dst = dst;
		const size_t plain = (size_t)kPerChannel * spec.channels;
		const unsigned first = n(100, 200), second = n(40, 80);
		for (unsigned i = 0; i < first + second; ++i) spec.frames.push_back(numbered(i, dst ? n(30, 100) * plain / 100 : plain));
		spec.tracks = {{0, first, "One"}, {first, second, "Two"}};
		const sacd_test::Image image = sacd_test::write_image(spec.channels == 6 ? "garbage-six.iso" : "garbage.iso", spec);
		const unsigned track = round % 8 >= 4 ? 1 : 0;
		const uint32_t from = image.first_sector[track ? first : 0], to = track ? image.last_audio_sector : image.last_sector[first - 1];
		const Given whole = give(image.path, track, {}, spec.frames);
		const uint32_t length = lengths[round % 5], at = round % 3 == 0 ? from : from + n(0, to - from - length - 1);
		SCOPED_TRACE("round " + std::to_string(round) + (dst ? ", DST, " : ", plain, ") + std::to_string(spec.channels) + " channels, track " + std::to_string(track + 1) + ", " + std::to_string(length) + " sectors at " + std::to_string(at - from) + " of " + std::to_string(to - from));
		for (uint32_t s = at; s < at + length; ++s) {
			Bytes sector(SACD_LSN_SIZE, 0);
			if (n(1, 5) > 1)
				for (auto& b : sector) b = (uint8_t)rng();
			sacd_test::smash_sector(image, s, sector);
		}
		const Given g = give(image.path, track, {}, spec.frames, 0, plain + (dst ? 16 : 0));
		EXPECT_EQ(g.frames.size(), whole.frames.size());
		unsigned lost = 0, late = 0;
		for (unsigned i = 0; i < whole.frames.size() && i < g.frames.size(); ++i) {
			const unsigned f = (unsigned)whole.frames[i];
			// (A DST frame that ends with the sector before: nothing tells that it was whole.)
			const bool touched = image.first_sector[f] < at + length && image.last_sector[f] + (dst ? 1 : 0) >= at;
			if (g.frames[i] >= 0 && g.frames[i] != whole.frames[i]) ++late;
			if (g.frames[i] < 0 && !touched) ++lost;
		}
		EXPECT_EQ(late, 0u) << "frames at another time than their own";
		EXPECT_EQ(lost, 0u) << "frames that lie elsewhere";
	}
}

// The numbers are gone by only where a disc has them. One whose time codes say nothing, or go on from another
// number in the middle of a track, and one whose sectors are otherwise marked, play whole, as they come.
TEST(SacdIso, ADiscWithOtherNumbersPlaysAsItComes) {
	std::mt19937 rng(19);
	const std::vector<std::pair<const char*, std::function<unsigned(unsigned)>>> numbers = {
		{"all zero", [](unsigned) { return 0u; }},
		{"at random", [&](unsigned) { return (unsigned)(rng() % 400000); }},
		{"no time at all", [](unsigned) { return 75u * 60 * 256; }},
		{"twice each", [](unsigned i) { return i / 2; }},
		{"backwards", [](unsigned i) { return 5000 - i; }},
		{"from another number", [](unsigned i) { return i + 7000; }},
		{"on from another in the middle", [](unsigned i) { return i < 60 ? i : i + 3; }},
		{"back in the middle", [](unsigned i) { return i < 60 ? i : i - 40; }},
		{"none from the middle on", [](unsigned i) { return i < 60 ? i : 0; }},
		{"as they should be", [](unsigned i) { return i; }},
	};
	for (const bool dst : {false, true})
		for (const auto& [name, number] : numbers)
			for (const unsigned other : {0u, 10u}) {
				SCOPED_TRACE(std::string(dst ? "DST, " : "plain, ") + name + (other ? ", other packets too" : ""));
				sacd_test::ImageSpec spec;
				spec.dst = dst;
				spec.other_packet = other;
				const size_t plain = (size_t)kPerChannel * 2;
				for (unsigned i = 0; i < 160; ++i) spec.frames.push_back(numbered(i, dst ? 300 + rng() % plain : plain));
				spec.tracks = {{0, 120, "One"}, {120, 40, "Two"}};
				const sacd_test::Image image = sacd_test::write_image("numbers.iso", spec);
				const Given whole = give(image.path, 0, {}, spec.frames);
				std::FILE* f = std::fopen(image.path.c_str(), "r+b");
				ASSERT_NE(f, nullptr);
				unsigned frame = 0;
				for (uint32_t lsn = image.first_audio_sector; lsn <= image.last_audio_sector; ++lsn) {
					Bytes s(SACD_LSN_SIZE);
					std::fseek(f, (long)lsn * SACD_LSN_SIZE, SEEK_SET);
					ASSERT_EQ(std::fread(s.data(), 1, s.size(), f), s.size());
					const unsigned begin = s[0] >> 2 & 7, packets = s[0] >> 5;
					for (unsigned k = 0; k < begin; ++k, ++frame) {
						const size_t at = 1 + 2 * packets + (dst ? 4 : 3) * k;
						const unsigned to = number(frame);
						s[at] = (uint8_t)(to / (75 * 60));
						s[at + 1] = to >= 75 * 60 * 256 ? 99 : (uint8_t)(to / 75 % 60);
						s[at + 2] = (uint8_t)(to % 75);
					}
					std::fseek(f, (long)lsn * SACD_LSN_SIZE, SEEK_SET);
					std::fwrite(s.data(), 1, s.size(), f);
				}
				std::fclose(f);
				const Given g = give(image.path, 0, {}, spec.frames);
				if (std::string(name) == "none from the middle on") {
					// (Told from garbage only after some sectors, which are lost; then it plays on.)
					EXPECT_EQ(g.frames.back(), whole.frames.back());
					EXPECT_GE(std::count_if(g.frames.begin(), g.frames.end(), [](int i) { return i >= 0; }), 100);
				} else {
					EXPECT_EQ(g.frames, whole.frames);
				}
			}
}

// A DST-compressed area. Some frames compress to a few hundred bytes, so several of them start in
// one sector, which is where cutting tracks at sector borders gets interesting.
TEST(SacdIso, DstAreaDecodesAndTracksStayInOrder) {
	const unsigned ch = 2;
	const size_t frame = (size_t)kPerChannel * ch;
	Disc d;
	d.channels = ch;
	sacd_test::ImageSpec spec;
	spec.channels = ch;
	spec.dst = true;
	spec.tracks = kTracks;
	dst_test::FrameParams fp;
	fp.channels = ch;
	fp.bytes_per_channel = kPerChannel;
	fp.filters = {{0, 0, 0, 0, 0, 0, 0, 100}};
	fp.probabilities = {{120, 70, 30, 10, 4, 2, 1, 1, 1, 1, 1, 1, 1}};
	std::mt19937 rng(41);
	size_t smallest = SIZE_MAX;
	for (unsigned i = 0; i < kFrames; ++i) {
		Bytes dsd(frame);
		if (i % 5 == 4) {
			for (auto& b : dsd) b = (uint8_t)rng();                      // noise: stored without compression
			spec.frames.push_back(dst_test::stored_frame(dsd.data(), frame));
		} else {
			const int noisy = i % 3 == 0 ? 60 : 4000;                    // some frames are almost pure repetition
			for (size_t k = 0; k < frame; ++k) dsd[k] = rng() % noisy == 0 ? (uint8_t)rng() : (uint8_t)(0x30 + i);
			spec.frames.push_back(dst_test::encode_frame(fp, dsd.data()));
		}
		smallest = std::min(smallest, spec.frames.back().size());
		d.dsd.push_back(dsd);
	}
	ASSERT_LT(smallest, 500u) << "the test needs some very small frames";
	d.image = sacd_test::write_image("dst.iso", spec);

	const auto tracks = expand_path(d.image.path);
	ASSERT_EQ(tracks.size(), 3u);
	Bytes all;
	for (unsigned t = 0; t < 3; ++t) {
		auto src = open_source(tracks[t]);
		EXPECT_EQ(src->codec(), "SACD ISO (DST)");
		EXPECT_NEAR(src->duration(), (kPlayed[t + 1] - kPlayed[t]) / 75.0, 1e-9);
		const Bytes part = test_files::read_all(*src, 5000);
		EXPECT_EQ(part.size() % frame, 0u);
		// A track may start a few frames early when several small frames share its first sector;
		// it then ends early by the same frames, so nothing is lost or repeated overall.
		EXPECT_NEAR((double)part.size() / frame, kPlayed[t + 1] - kPlayed[t], 3.0) << "track " << t + 1;
		all.insert(all.end(), part.begin(), part.end());
		EXPECT_EQ(src->damaged_frames(), 0u);
	}
	// Everything from (at most a few frames before) the first track to the end, exactly once.
	const Bytes whole = d.played(0, kFrames);
	ASSERT_LE(all.size(), whole.size());
	ASSERT_GE(all.size(), frame * (kFrames - 2));
	EXPECT_EQ(all, Bytes(whole.end() - (long)all.size(), whole.end()));
}

// An image file that ends before the disc does (seen on real rips): a track that is partly there
// plays as far as the file goes, with no silence added, and says how much is missing; a track that
// is not in the file at all cannot be opened.
TEST(SacdIso, ImageFileCutShort) {
	const Disc d = plain_disc("cut.iso");
	const size_t frame = (size_t)kPerChannel * 2;
	// keep the file up to the middle of frame 20 (in track 2) ...
	std::filesystem::resize_file(d.image.path, (uint64_t)(d.image.first_sector[20] + 2) * SACD_LSN_SIZE);
	auto tracks = expand_path(d.image.path);
	ASSERT_EQ(tracks.size(), 3u);
	auto first = open_source(tracks[0]);
	EXPECT_EQ(test_files::read_all(*first), d.played(2, 15));
	EXPECT_EQ(first->damaged_frames(), 0u);
	auto second = open_source(tracks[1]);
	EXPECT_NEAR(second->duration(), 11 / 75.0, 1e-9);               // still the length the disc lists
	EXPECT_EQ(test_files::read_all(*second), d.played(15, 20));      // frames 15..19 are complete in the file
	EXPECT_NEAR((double)second->damaged_frames(), 6.0, 1.0);         // frames 20..25 are missing
	EXPECT_THROW(open_source(tracks[2]), SourceError);
	// ... and seeking into the missing part ends the track instead of playing silence
	ASSERT_TRUE(second->seek(9.0 / 75));
	EXPECT_EQ(test_files::read_all(*second).size(), 0u);
	(void)frame;
}

// A copy broken off behind the stereo area has no table of the second area any more: the stereo area plays.
TEST(SacdIso, ACopyBrokenOffBeforeTheSecondAreaKeepsTheFirst) {
	sacd_test::ImageSpec stereo, six;
	stereo.tracks = six.tracks = kTracks;
	six.channels = 6;
	for (unsigned i = 0; i < kFrames; ++i) {
		stereo.frames.push_back(frame_dsd(i, 2));
		six.frames.push_back(frame_dsd(i, 6));
	}
	const sacd_test::Image img = sacd_test::write_image("broken-off.iso", stereo, &six);
	ASSERT_EQ(SacdSource::iso_track_count(img.path, TrackRef::Area::Multichannel), 3u);
	const Bytes whole = test_files::read_all(*open_source({img.path, 0, TrackRef::Area::Stereo}));
	// The second area's table lies behind the end of the file.
	{
		std::fstream f(img.path, std::ios::in | std::ios::out | std::ios::binary);
		Bytes toc(SACD_LSN_SIZE);
		f.seekg(510L * SACD_LSN_SIZE);
		f.read((char*)toc.data(), (long)toc.size());
		const Bytes was = {0, 0, (uint8_t)(sacd_test::kSecondAreaTocSector >> 8), (uint8_t)sacd_test::kSecondAreaTocSector};
		const auto at = std::search(toc.begin(), toc.end(), was.begin(), was.end());
		ASSERT_NE(at, toc.end());
		const Bytes far = {0, 0x10, 0, 0};
		f.seekp(510L * SACD_LSN_SIZE + (at - toc.begin()));
		f.write((const char*)far.data(), 4);
	}
	EXPECT_EQ(SacdSource::iso_track_count(img.path, TrackRef::Area::Stereo), 3u);
	EXPECT_EQ(expand_path(img.path).size(), 3u);
	EXPECT_EQ(test_files::read_all(*open_source({img.path, 0, TrackRef::Area::Stereo})), whole);
}

// An area is judged by its own table alone. In this image the first area's table has only the
// first of the two track lists and the second area's only the second, so neither area can be
// played. The reader used to take the second area all the same, with the first area's track list,
// which by then pointed into memory it had freed (a crafted image could crash the player).
TEST(SacdIso, AnAreaIsJudgedByItsOwnTableAlone) {
	sacd_test::ImageSpec stereo, six;
	stereo.tracks = six.tracks = kTracks;
	six.channels = 6;
	for (unsigned i = 0; i < kFrames; ++i) {
		stereo.frames.push_back(frame_dsd(i, 2));
		six.frames.push_back(frame_dsd(i, 6));
	}
	const sacd_test::Image img = sacd_test::write_image("halves.iso", stereo, &six);
	ASSERT_EQ(expand_path(img.path, true).size(), 3u);   // as written, both areas are whole
	// An area's table is a sector of its own, then the two track lists, the texts and the codes.
	// The first area loses its second list (a sector of zeros ends the reading of the table there).
	sacd_test::smash_sector(img, sacd_test::kAreaTocSector + 2, Bytes(SACD_LSN_SIZE, 0));
	// The second area has its second list also where its first one was.
	Bytes second_list(SACD_LSN_SIZE);
	{
		std::FILE* f = std::fopen(img.path.c_str(), "rb");
		ASSERT_NE(f, nullptr);
		std::fseek(f, (long)(sacd_test::kSecondAreaTocSector + 2) * SACD_LSN_SIZE, SEEK_SET);
		ASSERT_EQ(std::fread(second_list.data(), 1, second_list.size(), f), second_list.size());
		std::fclose(f);
	}
	sacd_test::smash_sector(img, sacd_test::kSecondAreaTocSector + 1, second_list);

	EXPECT_EQ(SacdSource::iso_track_count(img.path, TrackRef::Area::Stereo), 0u);
	EXPECT_EQ(SacdSource::iso_track_count(img.path, TrackRef::Area::Multichannel), 0u);
	EXPECT_TRUE(expand_path(img.path).empty());
	EXPECT_TRUE(expand_path(img.path, true).empty());
	EXPECT_THROW(open_source({img.path, 0, TrackRef::Area::Multichannel}), SourceError);
}

TEST(SacdIso, RejectsImagesThatAreNotSacd) {
	EXPECT_TRUE(expand_path(test_files::write_file("empty.iso", Bytes(3 * 1024 * 1024, 0))).empty());
	EXPECT_TRUE(expand_path(test_files::write_file("short.iso", Bytes(100, 1))).empty());
	EXPECT_THROW(open_source({test_files::write_file("noise.iso", Bytes(2 * 1024 * 1024, 0x5A)), 0}), SourceError);
}
