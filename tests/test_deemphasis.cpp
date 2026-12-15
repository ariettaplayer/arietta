// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Undoing pre-emphasis: the filter against the standard's curve, the stage, and the tracks that
// get it (those a disc or a sheet says were mastered with it, and no others).
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "engine/cue.h"
#include "engine/deemphasis.h"
#include "engine/player.h"
#include "engine/processor.h"
#include "engine/source.h"
#include "fake_output.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

constexpr double kPi = 3.14159265358979323846;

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

// 16-bit stereo noise at 44.1 kHz, a quarter of full scale, different everywhere.
Bytes noise(double seconds, unsigned seed) {
	std::mt19937 rng(seed);
	std::uniform_int_distribution<int> d(-8192, 8191);
	Bytes pcm((size_t)(seconds * 44100) * 4);
	for (size_t i = 0; i < pcm.size(); i += 2) {
		const int16_t v = (int16_t)d(rng);
		pcm[i] = (uint8_t)(v & 0xff);
		pcm[i + 1] = (uint8_t)((uint16_t)v >> 8);
	}
	return pcm;
}

AudioFormat cd_format() {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 44100;
	f.channels = 2;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	return f;
}

// What the stage makes of these samples, run by the test.
Bytes deemphasised(const Bytes& pcm) {
	auto stage = make_deemphasis(cd_format());
	Bytes out;
	stage->process(pcm.data(), pcm.size(), out);
	stage->finish(out);
	return out;
}

std::vector<float> floats(const Bytes& b) {
	std::vector<float> v(b.size() / 4);
	std::memcpy(v.data(), b.data(), v.size() * 4);
	return v;
}

}  // namespace

// The filter's level is the curve of the standard (50 and 15 microseconds) to a few hundredths of
// a dB, flat at the bottom, at every rate from 32 kHz up; below that there is none.
TEST(Deemphasis, TheFilterFollowsTheStandardsCurve) {
	EXPECT_NEAR(deemphasis_curve_db(0), 0.0, 1e-12);
	EXPECT_NEAR(deemphasis_curve_db(1000), -0.37, 0.01);    // the curve's own numbers
	EXPECT_NEAR(deemphasis_curve_db(10000), -7.60, 0.01);
	EXPECT_NEAR(deemphasis_curve_db(1e7), 20 * std::log10(15.0 / 50.0), 0.01);   // -10.46 dB at the top
	for (const uint32_t rate : {32000u, 44100u, 48000u, 88200u, 96000u, 176400u, 192000u}) {
		bool valid = false;
		double worst = 1;
		const Biquad f = deemphasis_filter(rate, &valid, &worst);
		ASSERT_TRUE(valid) << rate;
		EXPECT_LT(worst, rate < 44100 ? 0.08 : 0.06) << rate;
		EXPECT_NEAR(biquad_db(f, 1, rate), 0.0, 1e-3) << rate;
		const double top = std::min(20000.0, 0.45 * rate);
		for (const double hz : {100.0, 1000.0, 3183.0, 5000.0, 10610.0, 16000.0, top})
			if (hz <= top)
				EXPECT_NEAR(biquad_db(f, hz, rate), deemphasis_curve_db(hz), 0.08) << rate << " Hz " << hz;
	}
	bool valid = true;
	deemphasis_filter(22050, &valid);
	EXPECT_FALSE(valid);
	AudioFormat low = cd_format();
	low.rate = 22050;
	EXPECT_EQ(make_deemphasis(low), nullptr);
}

// The stage lowers each tone as the curve says, each channel by itself, and hands out float.
TEST(Deemphasis, TheStageLowersTheTrebleAsTheCurveSays) {
	auto stage = make_deemphasis(cd_format());
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	EXPECT_EQ(stage->output_format().rate, 44100u);
	EXPECT_NE(stage->description().find("de-emphasis"), std::string::npos);
	for (const double hz : {200.0, 1000.0, 4000.0, 10000.0, 15000.0}) {
		stage->reset();
		// Left the tone, right silence.
		const size_t frames = 44100;
		Bytes pcm(frames * 4, 0);
		for (size_t i = 0; i < frames; ++i) {
			const int16_t v = (int16_t)std::lround(16000 * std::sin(2 * kPi * hz * (double)i / 44100));
			pcm[i * 4] = (uint8_t)(v & 0xff);
			pcm[i * 4 + 1] = (uint8_t)((uint16_t)v >> 8);
		}
		Bytes out;
		stage->process(pcm.data(), pcm.size(), out);
		const std::vector<float> y = floats(out);
		ASSERT_EQ(y.size(), frames * 2);
		double in_power = 0, out_power = 0, right = 0;
		for (size_t i = frames / 2; i < frames; ++i) {   // after the filter has settled
			const double x = 16000 * std::sin(2 * kPi * hz * (double)i / 44100) / 32768.0;
			in_power += x * x;
			out_power += (double)y[i * 2] * y[i * 2];
			right += std::fabs(y[i * 2 + 1]);
		}
		EXPECT_NEAR(10 * std::log10(out_power / in_power), deemphasis_curve_db(hz), 0.08) << hz;
		EXPECT_EQ(right, 0.0) << hz;
	}
}

// "FLAGS PRE" is read for the track it stands under, among other flags.
TEST(Deemphasis, TheSheetSaysWhichTracks) {
	CueSheet sheet;
	ASSERT_TRUE(parse_cue("FILE \"a.wav\" WAVE\n"
	                      "  TRACK 01 AUDIO\n    FLAGS DCP\n    INDEX 01 00:00:00\n"
	                      "  TRACK 02 AUDIO\n    FLAGS DCP PRE\n    INDEX 01 00:02:00\n"
	                      "  TRACK 03 AUDIO\n    INDEX 01 00:04:00\n",
	                      "/nowhere", sheet));
	ASSERT_EQ(sheet.tracks.size(), 3u);
	EXPECT_FALSE(sheet.tracks[0].preemphasis);
	EXPECT_TRUE(sheet.tracks[1].preemphasis);
	EXPECT_FALSE(sheet.tracks[2].preemphasis);
}

// An album in one file whose sheet says its second track was mastered with pre-emphasis: that
// track goes through the stage (sample for sample what the stage makes of it), the others stay
// as they are, bit for bit. Switched off, nothing is touched.
TEST(Deemphasis, OnlyTheTrackThatSaysSo) {
	const fs::path dir = folder("deemphasis-album");
	const Bytes pcm = noise(6, 7);
	put(dir / "album.flac", test_files::flac_verbatim(2, 44100, pcm));
	put(dir / "album.cue",
	    "FILE \"album.flac\" WAVE\n"
	    "  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:00:00\n"
	    "  TRACK 02 AUDIO\n    TITLE \"Two\"\n    FLAGS PRE\n    INDEX 01 00:02:00\n"
	    "  TRACK 03 AUDIO\n    TITLE \"Three\"\n    INDEX 01 00:04:00\n");
	const std::vector<TrackRef> tracks = expand_path((dir / "album.cue").generic_string());
	ASSERT_EQ(tracks.size(), 3u);
	EXPECT_FALSE(open_source(tracks[0])->emphasised());
	EXPECT_TRUE(open_source(tracks[1])->emphasised());
	EXPECT_FALSE(open_source(tracks[2])->emphasised());

	const size_t two = 2 * 44100 * 4;
	const Bytes first(pcm.begin(), pcm.begin() + (long)two), second(pcm.begin() + (long)two, pcm.begin() + (long)(2 * two)), third(pcm.begin() + (long)(2 * two), pcm.end());
	{
		auto out = std::make_shared<fake::State>();
		Player player(std::make_unique<fake::Output>(out));
		std::vector<std::string> paths;
		PlayerEvents on;
		on.on_track = [&](const NowPlaying& np) { paths.push_back(np.output_path); };
		player.set_events(std::move(on));
		player.run(tracks);
		const auto streams = out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[0].heard, first);
		EXPECT_EQ(streams[1].format.pcm, PcmFormat::F32);
		EXPECT_EQ(streams[1].heard, deemphasised(second));
		EXPECT_EQ(streams[2].heard, third);
		ASSERT_EQ(paths.size(), 3u);
		EXPECT_EQ(paths[0].find("de-emphasis"), std::string::npos);
		EXPECT_NE(paths[1].find("de-emphasis by Arietta"), std::string::npos) << paths[1];
		EXPECT_EQ(paths[2].find("de-emphasis"), std::string::npos);
	}
	{
		auto out = std::make_shared<fake::State>();
		Player player(std::make_unique<fake::Output>(out));
		player.set_deemphasis(false);
		player.run(tracks);
		const auto streams = out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].heard, pcm);
	}
}

// An album in a file per track: the sheet beside the files says which file is such a track (the
// sheet names the WAV files the ripper wrote; the files are FLAC now). A file it does not name is
// left as it is.
TEST(Deemphasis, AFilePerTrack) {
	const fs::path dir = folder("deemphasis-files");
	put(dir / "01.flac", test_files::flac_verbatim(2, 44100, noise(1, 1)));
	put(dir / "02.flac", test_files::flac_verbatim(2, 44100, noise(1, 2)));
	put(dir / "03.flac", test_files::flac_verbatim(2, 44100, noise(1, 3)));
	put(dir / "album.cue",
	    "FILE \"01.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
	    "FILE \"02.wav\" WAVE\n  TRACK 02 AUDIO\n    FLAGS PRE\n    INDEX 01 00:00:00\n");
	EXPECT_FALSE(open_source({(dir / "01.flac").generic_string()})->emphasised());
	EXPECT_TRUE(open_source({(dir / "02.flac").generic_string()})->emphasised());
	EXPECT_FALSE(open_source({(dir / "03.flac").generic_string()})->emphasised());
}
