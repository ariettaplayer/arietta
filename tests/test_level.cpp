// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Playing everything equally loud: the rule for how much, the stage that does it, measuring a
// whole file, and the loudness a file's tags state.
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <vector>

#include "engine/level.h"
#include "engine/loudness.h"
#include "engine/processor.h"
#include "engine/source.h"
#include "library/tags.h"
#include "tag_test_files.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

std::vector<float> floats(const std::vector<uint8_t>& bytes) {
	std::vector<float> out(bytes.size() / 4);
	std::memcpy(out.data(), bytes.data(), out.size() * 4);
	return out;
}

AudioFormat pcm16(uint32_t rate, uint32_t channels) {
	AudioFormat f;
	f.rate = rate;
	f.channels = channels;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	return f;
}

Bytes constant16(size_t frames, int16_t value) {
	Bytes b(frames * 2);
	for (size_t i = 0; i < frames; ++i) std::memcpy(b.data() + i * 2, &value, 2);
	return b;
}

}  // namespace

TEST(Level, HowMuchByTheRules) {
	LoudnessValues v;
	v.has_track = v.has_album = true;
	v.track_gain_db = -8.0;
	v.album_gain_db = -6.5;
	v.track_peak = 0.95;
	v.album_peak = 0.99;
	// Off, and nothing known: nothing.
	EXPECT_FALSE(choose_level(LevelMode::Off, v, true).applies);
	EXPECT_FALSE(choose_level(LevelMode::Track, LoudnessValues{}, true).applies);
	EXPECT_EQ(choose_level(LevelMode::Off, v, true).linear(), 1.0);
	// By tracks, by albums.
	LevelChoice c = choose_level(LevelMode::Track, v, true);
	EXPECT_TRUE(c.applies);
	EXPECT_DOUBLE_EQ(c.db, -8.0);
	EXPECT_FALSE(c.by_album);
	EXPECT_FALSE(c.limited);
	EXPECT_NEAR(c.linear(), 0.398107, 1e-6);
	EXPECT_EQ(c.text(), "8.0 dB lower by Arietta (the track's loudness)");
	c = choose_level(LevelMode::Album, v, false);
	EXPECT_DOUBLE_EQ(c.db, -6.5);
	EXPECT_TRUE(c.by_album);
	EXPECT_EQ(c.text(), "6.5 dB lower by Arietta (the album's loudness)");
	// Automatic: by the album among its album, by the track alone.
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Auto, v, true).db, -6.5);
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Auto, v, false).db, -8.0);
	// The one that is known rather than none.
	LoudnessValues only_track = v, only_album = v;
	only_track.has_album = false;
	only_album.has_track = false;
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Album, only_track, true).db, -8.0);
	EXPECT_FALSE(choose_level(LevelMode::Album, only_track, true).by_album);
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Track, only_album, false).db, -6.5);
	EXPECT_TRUE(choose_level(LevelMode::Track, only_album, false).by_album);
	// Another loudness to aim at: 5 dB lower for the broadcasters' -23.
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Track, v, false, -23.0).db, -13.0);
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Track, v, false, -16.0).db, -6.0);
}

TEST(Level, NeverSoFarUpThatItClips) {
	LoudnessValues quiet;
	quiet.has_track = true;
	quiet.track_gain_db = 7.0;
	quiet.track_peak = 0.5;                                        // 6.02 dB of room
	LevelChoice c = choose_level(LevelMode::Track, quiet, false);
	EXPECT_TRUE(c.applies);
	EXPECT_NEAR(c.db, 6.0206, 1e-3);
	EXPECT_TRUE(c.limited);
	EXPECT_DOUBLE_EQ(c.wanted_db, 7.0);
	EXPECT_NEAR(c.linear() * 0.5, 1.0, 1e-9);                      // its highest sample lands on full scale, not above
	EXPECT_EQ(c.text(), "6.0 dB higher by Arietta (the track's loudness; 7.0 dB would clip)");
	quiet.track_peak = 0.25;
	c = choose_level(LevelMode::Track, quiet, false);
	EXPECT_DOUBLE_EQ(c.db, 7.0);
	EXPECT_FALSE(c.limited);
	EXPECT_EQ(c.text(), "7.0 dB higher by Arietta (the track's loudness)");
	// The highest sample is not known: not up at all.
	quiet.track_peak = 0;
	c = choose_level(LevelMode::Track, quiet, false);
	EXPECT_FALSE(c.applies);
	EXPECT_TRUE(c.limited);
	EXPECT_EQ(c.text(), "");
	// Down needs no room.
	quiet.track_gain_db = -3.0;
	EXPECT_DOUBLE_EQ(choose_level(LevelMode::Track, quiet, false).db, -3.0);
	// A peak above full scale (it lies between the samples of a loud master): a little lower still.
	LoudnessValues hot;
	hot.has_track = true;
	hot.track_gain_db = -1.0;
	hot.track_peak = 1.2;
	c = choose_level(LevelMode::Track, hot, false);
	EXPECT_NEAR(c.db, -1.5836, 1e-3);
	EXPECT_TRUE(c.limited);
	// An album whose own peak is not known goes by the track's.
	LoudnessValues album;
	album.has_album = album.has_track = true;
	album.album_gain_db = 4.0;
	album.track_peak = 0.7;
	c = choose_level(LevelMode::Album, album, true);
	EXPECT_NEAR(c.db, 3.098, 1e-3);
	// Nothing to do is nothing done.
	LoudnessValues level;
	level.has_track = true;
	level.track_peak = 0.9;
	EXPECT_FALSE(choose_level(LevelMode::Track, level, false).applies);
}

// The stage multiplies, at the level given for what comes; from the first sample for a stream's
// first track, and from the sample that is named for the tracks after it.
TEST(Level, TheStagePlaysEachTrackAtItsLevel) {
	const AudioFormat in = pcm16(8000, 1);
	auto stage = make_leveller(in);
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	EXPECT_EQ(stage->output_format().rate, 8000u);
	EXPECT_EQ(stage->description(), "");
	std::vector<uint8_t> out;
	stage->set_level(0.5, false);
	const Bytes a = constant16(1000, 16384);                       // 0.5 of full scale
	stage->process(a.data(), a.size(), out);
	// The next track: at once, from its first sample.
	stage->set_level(0.25, false);
	stage->process(a.data(), a.size(), out);
	std::vector<float> heard = floats(out);
	ASSERT_EQ(heard.size(), 2000u);
	for (size_t i = 0; i < 1000; ++i) ASSERT_EQ(heard[i], 0.25f) << i;
	for (size_t i = 1000; i < 2000; ++i) ASSERT_EQ(heard[i], 0.125f) << i;
	// Gliding: over ten milliseconds (80 samples here), beginning at the first sample of the new track.
	out.clear();
	stage->set_level(1.0, true);
	stage->process(a.data(), a.size(), out);
	heard = floats(out);
	EXPECT_EQ(heard[0], 0.125f);
	for (size_t i = 1; i < 80; ++i) {
		EXPECT_GT(heard[i], heard[i - 1]) << i;
		EXPECT_NEAR(heard[i], 0.125 + (0.5 - 0.125) * (double)i / 80, 1e-6) << i;
	}
	for (size_t i = 80; i < 1000; ++i) ASSERT_EQ(heard[i], 0.5f) << i;
	// "So many samples that come next still belong to the track before."
	out.clear();
	stage->set_level(0.5, false, 300);
	stage->process(a.data(), a.size(), out);
	heard = floats(out);
	for (size_t i = 0; i < 300; ++i) ASSERT_EQ(heard[i], 0.5f) << i;
	for (size_t i = 300; i < 1000; ++i) ASSERT_EQ(heard[i], 0.25f) << i;
	// Cut off (a seek) or ended: what was asked for last is the level, from the first sample.
	stage->set_level(2.0, true, 5000);
	stage->reset();
	out.clear();
	stage->process(a.data(), a.size(), out);
	EXPECT_EQ(floats(out)[0], 1.0f);
	stage->set_level(0.1, true);
	std::vector<uint8_t> rest;
	stage->finish(rest);
	EXPECT_TRUE(rest.empty());
	out.clear();
	stage->process(a.data(), a.size(), out);
	EXPECT_NEAR(floats(out)[0], 0.05, 1e-7);
	// At a factor of one the samples are the file's own, as floats.
	stage->reset();
	stage->set_level(1.0, false);
	Bytes ramp(2 * 65536);
	for (int v = -32768; v <= 32767; ++v) {
		const auto s = (int16_t)v;
		std::memcpy(ramp.data() + (size_t)(v + 32768) * 2, &s, 2);
	}
	out.clear();
	stage->process(ramp.data(), ramp.size(), out);
	heard = floats(out);
	for (int v = -32768; v <= 32767; ++v) ASSERT_EQ((int)std::lround(heard[(size_t)(v + 32768)] * 32768.0), v);
	EXPECT_EQ(make_leveller(AudioFormat{SampleKind::DSD, 2822400, 2}), nullptr);
}

// Behind the DSD converter, whose filter gives out a sample only when it has seen what follows:
// the level still changes at the sample where the next track begins.
TEST(Level, TheLevelChangesAtTheTracksFirstSampleBehindAFilterToo) {
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	dsd.bits = 1;
	auto converter = make_dsd_to_pcm(dsd, 44100);
	ASSERT_NE(converter, nullptr);
	const AudioFormat pcm = converter->output_format();
	auto chain = make_chain(std::move(converter), make_leveller(pcm));
	ASSERT_NE(chain, nullptr);
	// A steady level in the DSD: six ones in eight, which is half of full scale.
	const Bytes track(2822400 / 8 * 2 / 2, 0xEE);                  // half a second, two channels
	const size_t frames_per_track = 44100 / 2;
	std::vector<uint8_t> out;
	chain->set_level(1.0, false);
	// Fed in pieces, as the player feeds it.
	for (size_t at = 0; at < track.size(); at += 7056) chain->process(track.data() + at, std::min<size_t>(7056, track.size() - at), out);
	EXPECT_GT(chain->held_frames(), 0u);                           // the filter is holding the end of the first track
	EXPECT_EQ(out.size() / 8 + chain->held_frames(), frames_per_track);
	chain->set_level(0.5, false);
	for (size_t at = 0; at < track.size(); at += 7056) chain->process(track.data() + at, std::min<size_t>(7056, track.size() - at), out);
	chain->finish(out);
	const std::vector<float> heard = floats(out);
	ASSERT_EQ(heard.size(), frames_per_track * 2 * 2);
	// Away from the very start and end (where the filter runs in and out), the first track is at
	// 0.5 to its last sample and the second at 0.25 from its first.
	for (size_t f = 2000; f < frames_per_track; ++f) ASSERT_NEAR(heard[f * 2], 0.5, 1e-3) << f;
	for (size_t f = frames_per_track; f < 2 * frames_per_track - 2000; ++f) ASSERT_NEAR(heard[f * 2], 0.25, 1e-3) << f;
}

// A whole file measured: its loudness, its highest sample, and the blocks an album is measured from.
TEST(Level, MeasuresAFile) {
	// Twelve seconds of a 1 kHz tone at -20 dB in both channels, 16 bits at 44.1 kHz.
	const double amplitude = std::pow(10.0, -20.0 / 20.0);
	Bytes pcm(12 * 44100 * 4);
	for (size_t f = 0; f < pcm.size() / 4; ++f) {
		const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)f / 44100.0) * amplitude * 32767.0);
		std::memcpy(pcm.data() + f * 4, &v, 2);
		std::memcpy(pcm.data() + f * 4 + 2, &v, 2);
	}
	const std::string wav = test_files::write_file("measure.wav", test_files::wav(2, 44100, 16, pcm));
	LoudnessResult r = measure_loudness({wav});
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_NEAR(r.lufs, -20.0, 0.1);
	EXPECT_NEAR(r.sample_peak, amplitude, 1e-3);
	EXPECT_NEAR(r.true_peak, amplitude, 2e-3);
	EXPECT_NEAR(r.seconds, 12.0, 1e-6);
	EXPECT_EQ(r.blocks.size(), 12u * 10 - 3);
	// The same audio as FLAC, and a part of it (a track of a cue sheet).
	const std::string flac = test_files::write_file("measure.flac", test_files::flac_verbatim(2, 44100, pcm));
	r = measure_loudness({flac});
	ASSERT_TRUE(r.ok);
	EXPECT_NEAR(r.lufs, -20.0, 0.1);
	TrackRef part{flac};
	part.subtrack = 0;
	part.from = 2;
	part.to = 5;
	r = measure_loudness(part);
	ASSERT_TRUE(r.ok);
	EXPECT_NEAR(r.seconds, 3.0, 1e-6);
	EXPECT_NEAR(r.lufs, -20.0, 0.1);
	// DSD is measured as the PCM it converts to: a steady level has no loudness to speak of
	// (the weighting takes what does not move away), but it has a highest sample.
	const std::string dff = test_files::write_file("measure.dff", test_files::dsdiff_plain(2, Bytes(2822400 / 8 * 2 * 2, 0xEE)));
	r = measure_loudness({dff});
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_NEAR(r.seconds, 2.0, 0.01);
	EXPECT_NEAR(r.sample_peak, 0.5, 0.05);
	// What cannot be read says so; and it can be stopped.
	r = measure_loudness({(test_files::temp_dir() / "not-there.flac").generic_string()});
	EXPECT_FALSE(r.ok);
	EXPECT_FALSE(r.problem.empty());
	r = measure_loudness({wav}, [] { return true; });
	EXPECT_FALSE(r.ok);
}

// A tag that says what no music is is not believed: "+60 dB" with a peak of 0.001 raised a file of
// ordinary loudness by 60 dB, clipped at full scale, with levelling on; "inf" was read as a number.
// A gain is believed from -30 to +20 dB (ReplayGain's scanners give about -15 for the loudest
// masters and +15 for quiet classical music), a peak above 0 and up to 4; without a peak nothing
// is raised. Arietta's own measurements, made of the samples, are not held to it.
TEST(Level, WhatTheTagsSayIsBelievedOnlyWhereItCanBe) {
	const Bytes audio(4 * 44100, 0);
	const auto file = [&](const char* name, const test_files::Fields& fields) {
		return test_files::write_file(name, test_files::flac_with_block(test_files::flac_verbatim(2, 44100, audio), 4, test_files::vorbis_comments(fields)));
	};
	struct Case {
		const char* gain;
		const char* peak;
		bool gain_believed;
		double peak_kept;
	};
	for (const Case& c : {Case{"+60.00 dB", "0.001", false, 0}, Case{"inf dB", "0.5", false, 0}, Case{"nan", "0.5", false, 0}, Case{"-45 dB", "1.0", false, 0},
	                      Case{"+9.50 dB", "0.000001", true, 0}, Case{"+9.50 dB", "1e9", true, 0}, Case{"+9.50 dB", "nan", true, 0},
	                      Case{"+15.00 dB", "0.12", true, 0.12}, Case{"-14.00 dB", "1.2", true, 1.2}}) {
		const std::string path = file("rg-odd.flac", {{"REPLAYGAIN_TRACK_GAIN", c.gain}, {"REPLAYGAIN_TRACK_PEAK", c.peak}});
		const LoudnessValues l = open_source({path})->info().loudness;
		EXPECT_EQ(l.has_track, c.gain_believed) << c.gain << " " << c.peak;
		if (c.gain_believed) EXPECT_DOUBLE_EQ(l.track_peak, c.peak_kept) << c.gain << " " << c.peak;
		Tags tags;
		ASSERT_TRUE(read_tags(path, tags));
		EXPECT_EQ(tags.track_gain.known, c.gain_believed) << c.gain << " " << c.peak << " (the library's reader)";
		if (c.gain_believed) EXPECT_DOUBLE_EQ(tags.track_gain.peak, c.peak_kept) << c.gain << " " << c.peak << " (the library's reader)";
	}
	// Opus's way: 1/256 dB against -23 LUFS; 32767 would be +133 dB.
	const std::string r128 = file("r128-odd.flac", {{"R128_TRACK_GAIN", "32767"}});
	EXPECT_FALSE(open_source({r128})->info().loudness.has_track);
	Tags tags;
	ASSERT_TRUE(read_tags(r128, tags));
	EXPECT_FALSE(tags.track_gain.known);
}

// What a file's tags say about its loudness, as other programs write it.
TEST(Level, ReadsWhatTheTagsSay) {
	const Bytes audio(4 * 44100, 0);
	const auto file = [&](const char* name, const test_files::Fields& fields) {
		return test_files::write_file(name, test_files::flac_with_block(test_files::flac_verbatim(2, 44100, audio), 4, test_files::vorbis_comments(fields)));
	};
	LoudnessValues l = open_source({file("rg.flac", {{"REPLAYGAIN_TRACK_GAIN", "-7.25 dB"}, {"REPLAYGAIN_TRACK_PEAK", "0.977234"}, {"REPLAYGAIN_ALBUM_GAIN", "+1.50 dB"},
	                                                 {"REPLAYGAIN_ALBUM_PEAK", "1.000000"}, {"TITLE", "Tagged"}})})
	                           ->info()
	                           .loudness;
	EXPECT_TRUE(l.has_track);
	EXPECT_TRUE(l.has_album);
	EXPECT_DOUBLE_EQ(l.track_gain_db, -7.25);
	EXPECT_DOUBLE_EQ(l.track_peak, 0.977234);
	EXPECT_DOUBLE_EQ(l.album_gain_db, 1.5);
	EXPECT_DOUBLE_EQ(l.album_peak, 1.0);
	l = open_source({file("rg-lower.flac", {{"replaygain_track_gain", "-3.1 dB"}})})->info().loudness;
	EXPECT_TRUE(l.has_track);
	EXPECT_FALSE(l.has_album);
	EXPECT_DOUBLE_EQ(l.track_gain_db, -3.1);
	EXPECT_EQ(l.track_peak, 0);
	// The other way of writing it: 1/256 dB against a reference 5 dB lower.
	l = open_source({file("r128.flac", {{"R128_TRACK_GAIN", "-1280"}, {"R128_ALBUM_GAIN", "256"}})})->info().loudness;
	EXPECT_DOUBLE_EQ(l.track_gain_db, 0.0);
	EXPECT_DOUBLE_EQ(l.album_gain_db, 6.0);
	l = open_source({file("none.flac", {{"TITLE", "Plain"}, {"REPLAYGAIN_TRACK_GAIN", "loud"}})})->info().loudness;
	EXPECT_FALSE(l.any());
	// A part of a file: what the file says is about the album.
	TrackRef part{file("rg-part.flac", {{"REPLAYGAIN_TRACK_GAIN", "-5.0 dB"}, {"REPLAYGAIN_TRACK_PEAK", "0.9"}})};
	part.subtrack = 0;
	part.from = 1;
	part.to = 2;
	l = open_source(part)->info().loudness;
	EXPECT_FALSE(l.has_track);
	EXPECT_TRUE(l.has_album);
	EXPECT_DOUBLE_EQ(l.album_gain_db, -5.0);
	EXPECT_DOUBLE_EQ(l.album_peak, 0.9);
}

// Where Arietta changes the rate: a track at its own level whose peak lies above full scale is
// lowered by as much and a tenth of a dB; one within full scale, one whose peak is not known and
// one levelled by its loudness (within its peak already) are as they were.
TEST(Level, RoomForThePeaksBetweenTheSamples) {
	LoudnessValues v;
	v.has_track = true;
	v.track_gain_db = -4.0;
	v.track_peak = 1.2;
	const LevelChoice own = with_room_for_peaks(choose_level(LevelMode::Off, v, false), v);
	EXPECT_TRUE(own.applies);
	EXPECT_TRUE(own.for_peaks);
	EXPECT_NEAR(own.db, -20 * std::log10(1.2) - 0.1, 1e-9);
	EXPECT_EQ(own.text(), "1.7 dB lower by Arietta (room for the peaks between its samples, which its new rate brings out)");
	// At its own rate, a lossy file's: the same, for what comes out of its decoder. (The meter's peak
	// may lie between two samples: the words must hold for that too.)
	EXPECT_EQ(with_room_for_peaks({}, v, false, true).text(), "1.7 dB lower by Arietta (room for its peaks, which go above full scale in or between the samples of this lossy file)");
	v.album_peak = 1.4;
	EXPECT_EQ(with_room_for_peaks({}, v, true, true).text(), "3.0 dB lower by Arietta (room for the album's peaks, which go above full scale in or between the samples of its lossy files)");
	v.album_peak = 0;
	// Levelled, it is within its peak already: its loudness's own words.
	const LevelChoice levelled = with_room_for_peaks(choose_level(LevelMode::Track, v, false), v);
	EXPECT_FALSE(levelled.for_peaks);
	EXPECT_NEAR(levelled.db, -4.0, 1e-9);
	// Within full scale, or not known: nothing.
	for (const double peak : {0.99, 1.0, 0.0}) {
		v.track_peak = peak;
		v.album_peak = 0;
		EXPECT_FALSE(with_room_for_peaks(choose_level(LevelMode::Off, v, false), v).applies) << peak;
	}
	// A stale, lower album peak must never reduce the protection of a louder track.
	v.track_peak = 1.4;
	v.album_peak = 1.1;
	const auto stale = with_room_for_peaks({}, v, true);
	EXPECT_FALSE(stale.by_album);
	EXPECT_NEAR(stale.db, -20 * std::log10(1.4) - 0.1, 1e-9);
	v.track_peak = 0;
	// The album's peak where the track's is not known (it is at least as high).
	v.album_peak = 1.5;
	EXPECT_NEAR(with_room_for_peaks(LevelChoice{}, v).db, -20 * std::log10(1.5) - 0.1, 1e-9);
}
