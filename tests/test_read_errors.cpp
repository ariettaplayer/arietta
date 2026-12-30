// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A disk with a bad spot, or a share that goes away half way: what cannot be read is no end of the file.
// (Linux only: failing_reads.h gives the program a read(2) of its own.)
#undef _FORTIFY_SOURCE   // (that read() is defined here)
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "dolby_test_frames.h"
#include "dst_test_encoder.h"
#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/encoder.h"
#include "engine/loudness.h"
#include "engine/player.h"
#include "engine/source.h"
#include "failing_reads.h"
#include "game_music_files.h"
#include "fake_output.h"
#include "library/convert.h"
#include "library/library.h"
#include "library/loudness_job.h"
#include "library/scanner.h"
#include "sacd_test_image.h"
#include "test_files.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace arietta;
namespace fs = std::filesystem;
using test_files::Bytes;

namespace {

constexpr double kSeconds = 12;

// Noise in two channels at 44.1 kHz, the second half 12 dB louder than the first.
const Bytes& music() {
	static const Bytes made = [] {
		std::mt19937 rng(7);
		std::normal_distribution<double> d(0, 1);
		const size_t frames = (size_t)(kSeconds * 44100);
		Bytes b(frames * 4);
		for (size_t i = 0; i < frames * 2; ++i) {
			const double v = std::clamp(d(rng) * (i < frames ? 0.03 : 0.12), -0.9, 0.9);
			const auto s = (int16_t)std::lrint(v * 32767);
			b[2 * i] = (uint8_t)(s & 0xff), b[2 * i + 1] = (uint8_t)((uint16_t)s >> 8);
		}
		return b;
	}();
	return made;
}

std::string encoded(EncodeAs as, const fs::path& folder = test_files::temp_dir()) {
	const std::string path = (folder / (std::string("read-error-") + encode_kind(as).id + encode_kind(as).ending)).generic_string();
	if (encode_kind(as).lossless) {
		AudioFormat f;
		f.rate = 44100, f.channels = 2, f.pcm = PcmFormat::S16, f.bits = 16;
		Encoder e(path, f, {as, 0});
		e.write(music().data(), music().size());
		e.finish();
	} else {
		ConvertTrack job;
		job.ref.path = encoded(EncodeAs::Wav, folder);
		job.out = path;
		ConvertOptions options;
		options.as = as;
		const ConvertResult r = convert_track(job, options);
		EXPECT_TRUE(r.ok) << r.problem;
	}
	return path;
}

TrackRef file(const std::string& path) {
	TrackRef ref;
	ref.path = path;
	return ref;
}

// A file of each kind the encoder makes here, and DSDIFF, plain and compressed.
const std::vector<std::string>& files() {
	static const std::vector<std::string> all = [] {
		std::vector<std::string> out;
		for (const EncodeAs as : {EncodeAs::Flac, EncodeAs::Wav, EncodeAs::Mp3, EncodeAs::Opus, EncodeAs::Alac, EncodeAs::Aac})
			if (can_encode(as)) out.push_back(encoded(as));
		std::mt19937 rng(3);
		Bytes dsd(4704 * 2 * 150);
		for (auto& b : dsd) b = (uint8_t)rng();
		out.push_back(test_files::write_file("read-error-plain.dff", test_files::dsdiff_plain(2, dsd)));
		std::vector<Bytes> frames;
		for (size_t at = 0; at < dsd.size(); at += 4704 * 2) frames.push_back(dst_test::stored_frame(dsd.data() + at, 4704 * 2));
		out.push_back(test_files::write_file("read-error-dst.dff", test_files::dsdiff_dst(2, frames, false)));
		return out;
	}();
	return all;
}

// The ways a disk fails: one page that cannot be read, early in the file (where FFmpeg looks before the
// first sound) or half way, and nothing any more from half way on.
struct Fault {
	const char* name;
	double at;
	int64_t length;
};
const Fault kFaults[] = {{"a bad page early on", 0.1, 4096}, {"a bad page half way", 0.5, 4096}, {"gone from half way on", 0.5, INT64_MAX / 2}};
int64_t place(const std::string& path, double part) { return (int64_t)((double)fs::file_size(path) * part) / 4096 * 4096; }

struct Read {
	Bytes audio;
	std::string said;                // what the source threw, at its opening or while it was read
	bool opened = false;
};
Read read_through(std::unique_ptr<Source> (*open)(const TrackRef&), const TrackRef& ref) {
	Read r;
	try {
		const std::unique_ptr<Source> s = open(ref);
		r.opened = true;
		Bytes b(s->format().frame_bytes() * 4096);
		while (const size_t n = s->read(b.data(), b.size())) r.audio.insert(r.audio.end(), b.begin(), b.begin() + (ptrdiff_t)n);
	} catch (const std::exception& e) {
		r.said = e.what();
	}
	return r;
}
std::unique_ptr<Source> plainly(const TrackRef& ref) { return open_source(ref); }

}  // namespace

// What lies before the bad place is given, as it is without it, and then the source says that it could
// not read on. Until 2026-12-24 that place was taken for the file's end, without a word.
TEST(ReadErrors, WhatCannotBeReadIsNotTheEndOfTheFile) {
	for (const std::string& path : files()) {
		const Read whole = read_through(plainly, file(path));
		EXPECT_EQ(whole.said, "") << path << ": the true end is one";
		for (const Fault& fault : kFaults) {
			SCOPED_TRACE(fs::path(path).filename().string() + ", " + fault.name);
			FailingReads bad(path, place(path, fault.at), place(path, fault.at) + fault.length);
			const Read r = read_through(plainly, file(path));
			ASSERT_GT(bad.asked(), 0u) << "the fault was never met";
			EXPECT_FALSE(r.said.empty()) << r.audio.size() << " of " << whole.audio.size() << " bytes, and nothing said";
			if (!r.opened) continue;                 // (an M4A whose end, where its table lies, is gone)
			EXPECT_NE(r.said.find("could not be read on"), std::string::npos) << r.said;
			EXPECT_GE((double)r.audio.size(), (double)whole.audio.size() * (fault.at - 0.09)) << "what lies before it is heard";
			ASSERT_LE(r.audio.size(), whole.audio.size());
			// (All but the last block, which a lossy decoder ends on its own.)
			EXPECT_TRUE(std::equal(r.audio.begin(), r.audio.end() - (ptrdiff_t)std::min<size_t>(r.audio.size(), 65536), whole.audio.begin()));
		}
		// The disk is well again behind the place: a jump there plays on, to the true end. (FFmpeg finds a
		// place in an MP3 by reading its way there, so nothing behind it can be reached in one.)
		if (path.ends_with(".mp3")) continue;
		FailingReads bad(path, place(path, 0.5), place(path, 0.5) + 4096);
		const std::unique_ptr<Source> s = open_source(file(path));
		EXPECT_THROW((void)test_files::read_all(*s), SourceError) << path;
		ASSERT_TRUE(s->seek(s->duration() * 0.75)) << path;
		Bytes rest;
		EXPECT_NO_THROW(rest = test_files::read_all(*s)) << path;
		EXPECT_NEAR((double)rest.size(), (double)whole.audio.size() * 0.25, (double)whole.audio.size() * 0.02) << path;
	}
}

// A disc image is read by the sector, so what cannot be read there is silence as long as it was, and the
// music goes on behind it.
TEST(ReadErrors, ADiscImagePlaysOnBehindTheBadPlace) {
	constexpr size_t kFrame = 4704 * 2;
	sacd_test::ImageSpec spec;
	for (unsigned i = 0; i < 750; ++i) {
		std::mt19937 rng(i);
		Bytes f(kFrame);
		for (auto& b : f) b = (uint8_t)rng();
		spec.frames.push_back(std::move(f));
	}
	spec.tracks = {{0, 600, "One"}, {600, 150, "Two"}};
	const sacd_test::Image image = sacd_test::write_image("read-error.iso", spec);
	const Bytes silence(kFrame, 0x69);
	for (const uint32_t length : {1u, 2u, 200u}) {
		SCOPED_TRACE(length);
		const uint32_t from = image.first_sector[100] + 2, to = from + length;
		FailingReads bad(image.path, (int64_t)from * SACD_LSN_SIZE, (int64_t)to * SACD_LSN_SIZE);
		const std::unique_ptr<Source> s = open_source({image.path, 0});
		const Bytes got = test_files::read_all(*s);
		ASSERT_GT(bad.asked(), 0u);
		EXPECT_LE(bad.asked(), length) << "a disk may take seconds over each of these";
		ASSERT_EQ(got.size(), 600 * kFrame);
		unsigned lost = 0;
		for (unsigned i = 0; i < 600; ++i) {
			const bool touched = image.first_sector[i] < to && image.last_sector[i] >= from;
			const Bytes& meant = touched ? silence : spec.frames[i];
			lost += touched;
			EXPECT_TRUE(std::equal(meant.begin(), meant.end(), got.begin() + (ptrdiff_t)(i * kFrame))) << "frame " << i << (touched ? " (lost)" : "");
		}
		EXPECT_EQ(s->damaged_frames(), lost);
	}
}

// Nor is it for a stream handed to a receiver as it is.
TEST(ReadErrors, AStreamForAReceiverSaysItToo) {
	DOLBY_TEST_NEEDS("ac3");
	Bytes stream;
	for (const Bytes& f : dolby_test::frames(false, 8)) stream.insert(stream.end(), f.begin(), f.end());
	const std::string path = test_files::write_file("read-error.ac3", stream);
	const auto handed_over = [](const TrackRef& ref) -> std::unique_ptr<Source> {
		const std::unique_ptr<Source> decoded = open_source(ref);
		return open_bitstream(ref, *decoded, Coding::Ac3);
	};
	const Read whole = read_through(handed_over, file(path));
	EXPECT_EQ(whole.said, "");
	FailingReads bad(path, place(path, 0.5), place(path, 0.5) + 4096);
	const Read r = read_through(handed_over, file(path));
	ASSERT_GT(bad.asked(), 0u);
	EXPECT_NE(r.said.find("could not be read on"), std::string::npos) << r.audio.size() << " of " << whole.audio.size() << " bytes: " << r.said;
	EXPECT_GE(r.audio.size(), whole.audio.size() * 2 / 5);
}

// A copy that holds half the music is no copy: no file, and the reason.
TEST(ReadErrors, TheConverterDoesNotCallAHalfReadFileDone) {
	for (const std::string& path : files())
		for (const Fault& fault : kFaults) {
			SCOPED_TRACE(fs::path(path).filename().string() + ", " + fault.name);
			ConvertTrack job;
			job.ref = file(path);
			job.out = (test_files::temp_dir() / "read-error-copy.flac").generic_string();
			fs::remove(job.out);
			FailingReads bad(path, place(path, fault.at), place(path, fault.at) + fault.length);
			const ConvertResult r = convert_track(job, {});
			ASSERT_GT(bad.asked(), 0u);
			EXPECT_FALSE(r.ok);
			EXPECT_FALSE(r.problem.empty());
			EXPECT_FALSE(fs::exists(job.out));
		}
}

// A copy of a file with damaged pieces is whole in length, and says so.
TEST(ReadErrors, TheConverterSaysWhatWasDamaged) {
	std::ifstream in(encoded(EncodeAs::Flac), std::ios::binary);
	Bytes flac((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	for (size_t i = 0; i < 64; ++i) flac[flac.size() / 2 + i] ^= 0x55;
	ConvertTrack job;
	job.ref = file(test_files::write_file("read-error-damaged.flac", flac));
	job.out = (test_files::temp_dir() / "read-error-copy.wav").generic_string();
	ConvertOptions options;
	options.as = EncodeAs::Wav;
	const ConvertResult r = convert_track(job, options);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_NEAR(r.seconds, kSeconds, 0.001);
	ASSERT_EQ(r.notes.size(), 1u);
	EXPECT_NE(r.notes[0].find("damaged"), std::string::npos) << r.notes[0];
	job.ref = file(encoded(EncodeAs::Flac));
	EXPECT_TRUE(convert_track(job, options).notes.empty());
}

// What lies behind the last frame is none of the music: a tag of another kind, zeros a download left there.
// A copy of such a file holds all of it, and nothing is said of damage.
TEST(ReadErrors, WhatLiesBehindTheMusicIsNoDamage) {
	const auto slurp = [](const std::string& path) {
		std::ifstream in(path, std::ios::binary);
		return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	Bytes id3v1(128, 0), ape(5000, 0x41);
	std::memcpy(id3v1.data(), "TAGTitle", 8);
	const uint32_t version = 2000, size = 5000 - 32;
	for (const size_t at : {(size_t)0, ape.size() - 32}) {
		std::memcpy(&ape[at], "APETAGEX", 8);
		std::memcpy(&ape[at + 8], &version, 4);
		std::memcpy(&ape[at + 12], &size, 4);
	}
	const struct {
		const char* name;
		Bytes bytes;
	} behind[] = {{"an ID3v1 tag", id3v1}, {"an APE tag", ape}, {"zeros", Bytes(3000, 0)}, {"noise", Bytes(1000, 0x55)}};
	for (const EncodeAs as : {EncodeAs::Flac, EncodeAs::Wav, EncodeAs::Mp3, EncodeAs::Opus, EncodeAs::Alac, EncodeAs::Aac}) {
		if (!can_encode(as)) continue;
		const Bytes whole = slurp(encoded(as));
		const Bytes music = test_files::read_all(*open_source(file(encoded(as))));
		for (const auto& [name, bytes] : behind) {
			SCOPED_TRACE(std::string(encode_kind(as).name) + ", " + name + " behind it");
			Bytes b = whole;
			b.insert(b.end(), bytes.begin(), bytes.end());
			ConvertTrack job;
			job.ref = file(test_files::write_file(std::string("read-error-behind") + encode_kind(as).ending, b));
			job.out = (test_files::temp_dir() / "read-error-copy.wav").generic_string();
			ConvertOptions options;
			options.as = EncodeAs::Wav;
			const ConvertResult r = convert_track(job, options);
			ASSERT_TRUE(r.ok) << r.problem;
			const std::unique_ptr<Source> s = open_source(job.ref);
			const Bytes got = test_files::read_all(*s);
			// FFmpeg before 9 works out another length for an MP3 with something behind it than its header
			// names, so there it cannot be told from a last piece that was damaged: one is counted.
			const unsigned one = as == EncodeAs::Mp3 && avcodec_version() < AV_VERSION_INT(63, 0, 0) ? 1 : 0;
			if (got == music) {
				EXPECT_LE(r.notes.size(), one) << r.notes[0];
				EXPECT_LE(s->damaged_frames(), one);
			} else {
				ADD_FAILURE() << "read otherwise: " << got.size() << " bytes for " << music.size();
			}
			// Nor after a jump back from there.
			ASSERT_TRUE(s->seek(0.5));
			while (s->read(b.data(), 4096)) {}
			EXPECT_LE(s->damaged_frames(), 2 * one);
		}
	}
	// Damage in the last frame is damage, whatever lies behind it: silence in its place, and said.
	Bytes flac = slurp(encoded(EncodeAs::Flac));
	flac[flac.size() - 40] ^= 0x55;
	flac.insert(flac.end(), id3v1.begin(), id3v1.end());
	ConvertTrack job;
	job.ref = file(test_files::write_file("read-error-behind.flac", flac));
	job.out = (test_files::temp_dir() / "read-error-copy.wav").generic_string();
	ConvertOptions options;
	options.as = EncodeAs::Wav;
	const ConvertResult r = convert_track(job, options);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_NEAR(r.seconds, kSeconds, 0.0001);
	EXPECT_EQ(r.notes.size(), 1u);
}

// The loudness of half a file is not the track's.
TEST(ReadErrors, HalfAFileIsNotMeasured) {
	for (const std::string& path : files()) {
		ASSERT_TRUE(measure_loudness(file(path)).ok) << path;
		FailingReads bad(path, place(path, 0.5));
		const LoudnessResult half = measure_loudness(file(path));
		EXPECT_FALSE(half.ok) << path;
		EXPECT_FALSE(half.problem.empty()) << path;
	}
}

// In playback the listener is told that a track broke off.
TEST(ReadErrors, ThePlayerSaysThatATrackBrokeOff) {
	for (const std::string& path : files()) {
		std::vector<std::string> said;
		std::mutex mutex;
		{
			Player player{std::make_unique<fake::Output>(std::make_shared<fake::State>())};
			PlayerEvents events;
			events.on_error = [&](const std::string& what) {
				std::lock_guard lock(mutex);
				said.push_back(what);
			};
			player.set_events(std::move(events));
			FailingReads bad(path, place(path, 0.5), place(path, 0.5) + 4096);
			player.run({file(path)});
			ASSERT_GT(bad.asked(), 0u);
		}
		EXPECT_TRUE(std::any_of(said.begin(), said.end(), [](const std::string& s) { return s.find("could not be read on") != std::string::npos; })) << path << ": " << (said.empty() ? "nothing" : said[0]);
	}
}

// The whole way: an album written as other files while its disk fails, and written again once it is well;
// and measured while it fails, and again.
TEST(ReadErrors, WhatAFailingDiskKeptBackIsMadeOnceItIsWell) {
	const fs::path root = test_files::temp_dir() / "read-errors-library", folder = test_files::temp_dir() / "read-errors-card";
	fs::remove_all(root);
	fs::remove_all(folder);
	const std::string path = (root / "Ann - An Album" / "01 Song.flac").generic_string(), none = (test_files::temp_dir() / "no-helper-here").generic_string();
	fs::create_directories(fs::path(path).parent_path());
	fs::create_directories(folder);
	fs::rename(encoded(EncodeAs::Flac, root), path);
	Library library(":memory:");
	library.add_root(root.generic_string());
	ScanOptions scanning;
	scanning.helper = none;
	ASSERT_EQ(scan(library, scanning).added, 1u);
	const int64_t album = library.albums().at(0).id, track = library.album_tracks(album).at(0).id;
	ConvertJob job;
	job.tracks = {track};
	job.owners = {"album:" + std::to_string(album)};
	job.folder = folder.generic_string();
	job.helper = none;
	MeasureOptions measuring;
	measuring.helper = none;
	TrackRow row;
	{
		FailingReads bad(path, place(path, 0.5), place(path, 0.5) + 4096);
		const ConvertReport r = convert_tracks(library, job);
		ASSERT_GT(bad.asked(), 0u);
		EXPECT_EQ(r.problems.size(), 1u);
		EXPECT_EQ(r.made, 0u);
		EXPECT_EQ(measure_library(library, measuring).problems.size(), 1u);
		ASSERT_TRUE(library.track(track, row));
		EXPECT_FALSE(row.measured);
	}
	EXPECT_EQ(convert_tracks(library, job).made, 1u);
	double length = 0;
	for (const auto& e : fs::recursive_directory_iterator(folder))
		if (e.path().extension() == ".flac") length = open_source(file(e.path().generic_string()))->duration();
	EXPECT_NEAR(length, kSeconds, 0.01);
	EXPECT_EQ(library.loudness_work().size(), 1u);
	measure_library(library, measuring);
	ASSERT_TRUE(library.track(track, row));
	EXPECT_TRUE(row.measured);
}

// The same for a disc image, which plays on in silence behind what cannot be read: that silence is neither
// copied nor measured as the track's. (It was, and kept for good: the copy counted as made.)
TEST(ReadErrors, SilenceForWhatADiskDidNotGiveIsNotKept) {
	for (const bool dst : {false, true}) {
		SCOPED_TRACE(dst ? "DST" : "plain");
		sacd_test::ImageSpec spec;
		spec.dst = dst;
		std::mt19937 rng(5);
		for (unsigned i = 0; i < 300; ++i) {
			Bytes f(4704 * 2);
			for (auto& b : f) b = (uint8_t)rng();
			spec.frames.push_back(dst ? dst_test::stored_frame(f.data(), f.size()) : f);
		}
		spec.tracks = {{0, 150, "One"}, {150, 150, "Two"}};
		const sacd_test::Image image = sacd_test::write_image("read-error-kept.iso", spec);
		const fs::path root = test_files::temp_dir() / "read-errors-library", folder = test_files::temp_dir() / "read-errors-card";
		fs::remove_all(root);
		fs::remove_all(folder);
		const std::string path = (root / "Ann - A Disc" / "disc.iso").generic_string(), none = (test_files::temp_dir() / "no-helper-here").generic_string();
		fs::create_directories(fs::path(path).parent_path());
		fs::create_directories(folder);
		fs::rename(image.path, path);
		Library library(":memory:");
		library.add_root(root.generic_string());
		ScanOptions scanning;
		scanning.helper = none;
		ASSERT_EQ(scan(library, scanning).added, 1u);
		ConvertJob job;
		for (const TrackRow& t : library.album_tracks(library.albums().at(0).id)) job.tracks.push_back(t.id);
		ASSERT_EQ(job.tracks.size(), 2u);
		job.folder = folder.generic_string();
		job.helper = none;
		MeasureOptions measuring;
		measuring.helper = none;
		const auto measured = [&](size_t track) {
			TrackRow row;
			return library.track(job.tracks[track], row) && row.measured;
		};
		const auto at = [&](unsigned frame) { return (int64_t)image.first_sector[frame] * SACD_LSN_SIZE; };
		{
			// Gone from the middle of the first track on.
			FailingReads bad(path, at(75));
			const ConvertReport r = convert_tracks(library, job);
			ASSERT_GT(bad.asked(), 0u);
			EXPECT_EQ(r.made, 0u);
			ASSERT_EQ(r.problems.size(), 2u);
			EXPECT_NE(r.problems[0].second.find("could not be read"), std::string::npos) << r.problems[0].second;
			EXPECT_EQ(measure_library(library, measuring).problems.size(), 2u);
			EXPECT_FALSE(measured(0) || measured(1));
		}
		// One bad sector in the second track: the first is whole.
		{
			FailingReads bad(path, at(225), at(225) + SACD_LSN_SIZE);
			const ConvertReport r = convert_tracks(library, job);
			ASSERT_GT(bad.asked(), 0u);
			EXPECT_EQ(r.made, 1u);
			EXPECT_EQ(r.problems.size(), 1u);
		}
		const ConvertReport r = convert_tracks(library, job);
		EXPECT_EQ(r.made, 1u);
		EXPECT_EQ(r.kept, 1u);
		EXPECT_TRUE(r.problems.empty() && r.notes.empty());
		{
			FailingReads bad(path, at(225), at(225) + SACD_LSN_SIZE);
			measure_library(library, measuring);
			EXPECT_TRUE(measured(0));
			EXPECT_FALSE(measured(1));
			EXPECT_EQ(library.loudness_work().size(), 1u);
		}
		measure_library(library, measuring);
		EXPECT_TRUE(measured(0) && measured(1));
		// Damage that is in the file is copied, as silence, and said: no other day makes it better.
		sacd_test::smash_sector({path, {}, {}, 0, 0, 0}, image.first_sector[75] + 1, Bytes(SACD_LSN_SIZE, 0));
		TrackRow row;
		ASSERT_TRUE(library.track(job.tracks[0], row));
		ConvertTrack one;
		one.ref = row.ref();
		one.out = (test_files::temp_dir() / "read-error-copy.flac").generic_string();
		const ConvertResult made = convert_track(one, {});
		EXPECT_TRUE(made.ok) << made.problem;
		EXPECT_EQ(made.notes.size(), 1u);
	}
}

// A folder lists a file, and the disk cannot say what it is just now: nothing is known of it, least of all that it is
// gone. (It was marked as missing, and forgotten after a month of it with its rating.) The same goes for a sheet, by
// which a file beside it has its tracks, and for a playlist.
TEST(ReadErrors, AFileThatCannotBeLookedAtIsNotGone) {
	const fs::path root = test_files::temp_dir() / "look-errors";
	fs::remove_all(root);
	fs::create_directories(root / "Songs");
	fs::create_directories(root / "Whole");
	const auto put = [&](const std::string& inside, const Bytes& data) { std::ofstream(root / inside, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size()); };
	const auto text = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
	put("Songs/keep.wav", test_files::wav(1, 8000, 16, Bytes(16000, 1)));
	put("Songs/drop.wav", test_files::wav(1, 8000, 16, Bytes(16002, 2)));
	put("Whole/whole.wav", test_files::wav(2, 44100, 16, Bytes(44100 * 4 * 4, 3)));
	put("Whole/whole.cue", text("FILE \"whole.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:02:00\n"));
	put("mine.m3u8", text("#EXTM3U\nSongs/keep.wav\n"));
	Library library(":memory:");
	int64_t later = 0;
	library.set_clock([&] { return (int64_t)std::time(nullptr) + later; });
	const int64_t id = library.add_root(root.generic_string());
	ScanOptions options;
	options.helper = "/nonexistent/arietta-probe";
	const auto titles = [&] {
		std::vector<std::string> out;
		for (const TrackRow& t : library.tracks_under(id, "")) out.push_back((t.title.empty() ? fs::path(t.path).stem().generic_string() : t.title) + " " + std::to_string(t.rating));
		std::sort(out.begin(), out.end());
		return out;
	};
	scan(library, options);
	for (const TrackRow& t : library.tracks_under(id, "")) library.set_rating(t.id, 9);
	const std::vector<std::string> before = titles();
	ASSERT_EQ(before.size(), 4u);
	ASSERT_EQ(library.playlists().size(), 1u);
	for (const std::string bad : {"Songs/drop.wav", "Whole/whole.cue", "Whole/whole.wav", "mine.m3u8"}) {
		SCOPED_TRACE(bad);
		{
			const FailingLook fails((root / bad).generic_string());
			for (int month = 0; month < 3; ++month) {
				const ScanResult r = scan(library, options);
				EXPECT_EQ(r.missing, 0u);
				EXPECT_EQ(r.added + r.changed + r.moved, 0u);
				if (bad != "mine.m3u8") EXPECT_EQ(r.unseen, std::vector<std::string>{(root / bad).generic_string()});
				EXPECT_EQ(titles(), before);
				later += 40 * 86400;
			}
		}
		const ScanResult r = scan(library, options);
		EXPECT_EQ(r.missing + r.added + r.changed + r.moved, 0u);
		EXPECT_EQ(titles(), before);
		EXPECT_EQ(library.playlists().size(), 1u);
	}
	// One that went while the folder was being listed is gone all the same.
	const FailingLook gone((root / "Songs/drop.wav").generic_string(), ENOENT);
	EXPECT_EQ(scan(library, options).missing, 1u);
}

// Which files of a Blu-ray are music, and which songs a game's file holds, is said by lists beside them: while one of
// those cannot be read the files stay what they were.
TEST(ReadErrors, AListBesideTheMusicThatCannotBeReadChangesNothing) {
	const fs::path root = test_files::temp_dir() / "look-lists";
	fs::remove_all(root);
	const std::string disc = "Concert/BDMV/";
	for (const char* folder : {"Concert/BDMV/STREAM", "Concert/BDMV/PLAYLIST", "Game", "Songs"}) fs::create_directories(root / folder);
	const auto put = [&](const std::string& inside, const Bytes& data) { std::ofstream(root / inside, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size()); };
	put("Songs/one.wav", test_files::wav(1, 8000, 16, Bytes(16000, 1)));
	put(disc + "STREAM/00001.m2ts", test_files::wav(1, 8000, 16, Bytes(16000)));
	put(disc + "STREAM/00002.m2ts", test_files::wav(1, 8000, 16, Bytes(16000)));
	Bytes list(140);
	const auto text = [&](size_t p, std::string_view t) { std::copy(t.begin(), t.end(), list.begin() + (ptrdiff_t)p); };
	text(0, "MPLS0200");
	list[11] = 40, list[15] = 100, list[47] = 2, list[51] = list[73] = 20;
	text(52, "00002M2TS");
	text(74, "00001M2TS");
	list[71] = list[93] = 1, list[105] = 2, list[107] = list[121] = list[123] = 1;
	put(disc + "PLAYLIST/00001.mpls", list);
	put("Game/game.nsf", game_music_files::nsf({440, 660, 880}));
	const std::string songs = "# @TITLE The Game\ngame.nsf::NSF,2,Second,0:02,,1\ngame.nsf::NSF,1,First,0:02,,1\n";
	put("Game/game.m3u", Bytes(songs.begin(), songs.end()));
	Library library(":memory:");
	const int64_t id = library.add_root(root.generic_string());
	ScanOptions options;
	options.helper = "/nonexistent/arietta-probe";
	scan(library, options);
	const auto known = [&] {
		std::string out;
		for (const TrackRow& t : library.tracks_under(id, "")) out += std::to_string(t.id) + ":" + t.title + "/" + std::to_string(t.rating) + " ";
		return out;
	};
	for (const TrackRow& t : library.tracks_under(id, "")) library.set_rating(t.id, 7);
	const std::string before = known();
	const auto missing = [&] { return library.gone_files().size(); };
	for (const std::string bad : {disc + "PLAYLIST/00001.mpls", std::string("Game/game.m3u")}) {
		SCOPED_TRACE(bad);
		{
			const FailingLook fails((root / bad).generic_string());
			const ScanResult r = scan(library, options);
			EXPECT_EQ(r.missing + r.changed + r.added + r.moved, 0u);
			EXPECT_FALSE(r.unseen.empty());
			EXPECT_EQ(known(), before);
			EXPECT_EQ(missing(), 0u);
		}
		const ScanResult r = scan(library, options);
		EXPECT_EQ(r.missing + r.changed + r.added + r.moved, 0u);
		EXPECT_TRUE(r.unseen.empty());
		EXPECT_EQ(known(), before);
	}
}
