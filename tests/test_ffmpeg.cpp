// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The FFmpeg-backed source, with WAV files the tests write themselves.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>
#include <string>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <random>

#include "engine/ffmpeg_source.h"
#include "engine/source.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {
Bytes noise(size_t n, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes v(n);
	for (auto& b : v) b = (uint8_t)rng();
	return v;
}
}  // namespace

TEST(FfmpegSource, Pcm16ComesOutUnchanged) {
	const Bytes pcm = noise(2 * 2 * 3000, 1);
	auto src = open_source({test_files::write_file("s16.wav", test_files::wav(2, 44100, 16, pcm))});
	EXPECT_EQ(src->format().kind, SampleKind::PCM);
	EXPECT_EQ(src->format().pcm, PcmFormat::S16);
	EXPECT_EQ(src->format().bits, 16u);
	EXPECT_EQ(src->format().rate, 44100u);
	EXPECT_EQ(test_files::read_all(*src), pcm);
	EXPECT_EQ(src->damaged_frames(), 0u);
	EXPECT_FALSE(src->converted_from_dsd());
}

TEST(FfmpegSource, Pcm24TravelsInTheTopOf32BitWords) {
	const Bytes pcm = noise(3 * 2 * 3000, 2);
	auto src = open_source({test_files::write_file("s24.wav", test_files::wav(2, 96000, 24, pcm))});
	EXPECT_EQ(src->format().pcm, PcmFormat::S32);
	EXPECT_EQ(src->format().bits, 24u);
	EXPECT_EQ(src->format().rate, 96000u);
	const Bytes out = test_files::read_all(*src);
	ASSERT_EQ(out.size(), pcm.size() / 3 * 4);
	for (size_t i = 0; i < pcm.size() / 3; ++i) {
		ASSERT_EQ(out[4 * i], 0) << i;   // nothing added below the 24 bits
		ASSERT_EQ(out[4 * i + 1], pcm[3 * i]) << i;
		ASSERT_EQ(out[4 * i + 2], pcm[3 * i + 1]) << i;
		ASSERT_EQ(out[4 * i + 3], pcm[3 * i + 2]) << i;
	}
}

// A float file may hold what is no number at all (NaN, infinity), by a fault of the program that
// wrote it or on purpose. Handed on as it came, one such sample was a click at full scale on its
// way to a card (no integer holds it), and behind it every filter that feeds back on itself
// (the equaliser, the modulator of "everything as DSD") gave nothing but that for the rest of the
// stream. It comes out as silence, a sample beyond anything a recording holds is held where
// sums of it stay numbers, and every other sample is the file's own, bit for bit.
TEST(FfmpegSource, WhatIsNoNumberInAFloatFileIsSilence) {
	const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
	std::vector<float> samples(2 * 2000);
	std::mt19937 rng(5);
	std::uniform_real_distribution<float> any(-1.0f, 1.0f);
	for (float& v : samples) v = any(rng);
	samples[10] = nan;
	samples[11] = -nan;
	samples[400] = inf;
	samples[401] = -inf;
	samples[900] = 3.0e38f;          // a number, and nothing a recording holds
	samples[901] = -3.0e38f;
	samples[1300] = 1.5f;            // over full scale: the file's own, left as it is
	samples[1301] = std::numeric_limits<float>::denorm_min();
	auto src = open_source({test_files::write_file("f32-nan.wav", test_files::wav_float(2, 48000, samples))});
	ASSERT_EQ(src->format().pcm, PcmFormat::F32);
	const Bytes out = test_files::read_all(*src);
	ASSERT_EQ(out.size(), samples.size() * 4);
	for (size_t i = 0; i < samples.size(); ++i) {
		float got;
		std::memcpy(&got, out.data() + 4 * i, 4);
		if (i == 10 || i == 11 || i == 400 || i == 401) {
			EXPECT_EQ(got, 0.0f) << i;
		} else if (i == 900 || i == 901) {
			EXPECT_TRUE(std::isfinite(got)) << i;
			EXPECT_EQ(std::fabs(got), 1.0e9f) << i;
			EXPECT_EQ(std::signbit(got), i == 901) << i;
		} else {
			ASSERT_EQ(std::memcmp(&got, &samples[i], 4), 0) << i;
		}
	}
}

// FFmpeg reads "name: rest" as a URL with protocol "name". A file called that must still open,
// also by a relative path.
// A seek goes to the sample asked for, not to the start of the packet it lies in. The FLAC file here
// has blocks of 4096 samples, and every frame says which one it is: left holds the low 16 bits of
// its number, right the high ones.
TEST(FfmpegSource, SeeksToTheSampleNotToThePacket) {
	const uint32_t rate = 44100;
	const size_t frames = rate * 6;
	Bytes pcm;
	for (size_t i = 0; i < frames; ++i) {
		test_files::put_le(pcm, i & 0xFFFF, 2);
		test_files::put_le(pcm, i >> 16, 2);
	}
	auto src = open_source({test_files::write_file("blocks.flac", test_files::flac_verbatim(2, rate, pcm))});
	ASSERT_EQ(src->codec(), "FLAC");
	ASSERT_EQ(src->format().rate, rate);
	EXPECT_NEAR(src->duration(), 6.0, 0.01);
	const auto number_of = [](const uint8_t* p) { return (size_t)p[0] | (size_t)p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24; };
	uint8_t buf[4096];
	ASSERT_EQ(src->read(buf, 4), 4u);
	EXPECT_EQ(number_of(buf), 0u);
	for (double seconds : {1.2345, 0.05, 4.9999, 3.0, 0.0, 5.99}) {
		ASSERT_TRUE(src->seek(seconds)) << seconds;
		const auto wanted = (size_t)std::llround(seconds * rate);
		const size_t got = src->read(buf, sizeof buf);
		ASSERT_EQ(got, std::min(sizeof buf, (frames - wanted) * 4)) << seconds;   // a full buffer, or what is left of the file
		EXPECT_EQ(number_of(buf), wanted) << seconds;
		// and it carries on from there without a gap, across the end of the block
		for (size_t i = 1; i < got / 4; ++i) ASSERT_EQ(number_of(buf + 4 * i), wanted + i) << seconds;
	}
	// The whole file still comes out, to the last sample.
	ASSERT_TRUE(src->seek(0));
	EXPECT_EQ(test_files::read_all(*src), pcm);
}

// The same for formats the tests cannot write themselves (MP3, Vorbis, Opus, AAC, WMA ...): after a
// seek the audio must be the audio a straight decode has at that place. Skipped unless
// ARIETTA_TEST_SEEK_FILES names files (separated by colons) with at least ten seconds of anything
// but a steady tone; `ffmpeg -f lavfi -i anoisesrc=d=20:c=pink -c:a libvorbis noise.ogg` makes one.
TEST(FfmpegSource, AfterASeekTheAudioIsWhatAStraightDecodeHasThere) {
	const char* list = std::getenv("ARIETTA_TEST_SEEK_FILES");
	if (!list || !*list) GTEST_SKIP() << "ARIETTA_TEST_SEEK_FILES is not set";
	std::string all = list;
	for (size_t start = 0; start <= all.size();) {
		const size_t end = std::min(all.find(':', start), all.size());
		const std::string path = all.substr(start, end - start);
		start = end + 1;
		if (path.empty()) continue;
		SCOPED_TRACE(path);
		auto src = open_source({path});
		const AudioFormat f = src->format();
		ASSERT_EQ(f.kind, SampleKind::PCM);
		const size_t frame = f.frame_bytes(), width = frame / f.channels;
		// the left channel as numbers
		const auto left = [&](const Bytes& raw) {
			std::vector<double> out(raw.size() / frame);
			for (size_t i = 0; i < out.size(); ++i) {
				const uint8_t* p = raw.data() + i * frame;
				if (f.pcm == PcmFormat::S16) {
					int16_t v;
					std::memcpy(&v, p, 2);
					out[i] = v / 32768.0;
				} else if (f.pcm == PcmFormat::S32) {
					int32_t v;
					std::memcpy(&v, p, 4);
					out[i] = v / 2147483648.0;
				} else {
					float v;
					std::memcpy(&v, p, 4);
					out[i] = v;
				}
			}
			(void)width;
			return out;
		};
		const std::vector<double> whole = left(test_files::read_all(*src));
		ASSERT_GT(whole.size(), (size_t)f.rate * 10);
		for (double seconds : {3.21987, 0.7, 8.5, 0.0, 6.0001}) {
			ASSERT_TRUE(src->seek(seconds)) << seconds;
			Bytes raw(frame * 4000);
			raw.resize(src->read(raw.data(), raw.size()));
			const std::vector<double> part = left(raw);
			ASSERT_EQ(part.size(), 4000u) << seconds;
			const auto at = (long)std::llround(seconds * f.rate);
			// Where in the straight decode does this piece fit best, within a tenth of a second either way?
			double best = 1e300, level = 0;
			long best_shift = 0;
			const long reach = (long)f.rate / 10;
			for (long shift = -reach; shift <= reach; ++shift) {
				if (at + shift < 0 || (size_t)(at + shift) + part.size() > whole.size()) continue;
				double sum = 0;
				for (size_t i = 1000; i < 3000 && sum < best; ++i) sum += std::fabs(whole[(size_t)(at + shift) + i] - part[i]);
				if (sum < best) {
					best = sum;
					best_shift = shift;
				}
			}
			for (size_t i = 1000; i < 3000; ++i) level += std::fabs(part[i]);
			// To the sample, except where the file itself counts time in milliseconds (ASF does).
			EXPECT_LE(std::labs(best_shift), (long)f.rate / 1000) << seconds << " s: the audio after the seek is " << best_shift << " samples off";
			// and it is the same audio, from its first sample on (the decoder had its run-up)
			double first = 0, first_level = 0;
			for (size_t i = 0; i < 400; ++i) {
				first += std::fabs(whole[(size_t)(at + best_shift) + i] - part[i]);
				first_level += std::fabs(whole[(size_t)(at + best_shift) + i]);
			}
			EXPECT_LT(best, level * 0.02) << seconds;
			EXPECT_LT(first, first_level * 0.05 + 1e-6) << seconds << " s: the first samples after the seek differ from a straight decode";
		}
	}
}

// One wrong bit in a lossless file: its checksum tells, and what it spoils is silence of the same length, said and not
// played as if it were the music. (FFmpeg looks at the checksums only where it is asked to.)
TEST(FfmpegSource, ADamagedFrameOfALosslessFileIsSilenceAndSaid) {
	const size_t frames = 5 * 4096 + 1000;
	Bytes pcm(frames * 4);
	std::mt19937 noise(5);
	for (size_t i = 0; i < pcm.size(); i += 2) {
		const int16_t v = (int16_t)((int)(noise() % 12000) - 6000);
		pcm[i] = (uint8_t)v;
		pcm[i + 1] = (uint8_t)(v >> 8);
	}
	const Bytes good = test_files::flac_verbatim(2, 44100, pcm);
	const size_t head = 4 + 4 + 34, each = (good.size() - head - (2 * (1 + 2000) + 8 + 2)) / 5;    // (the last frame is shorter)
	for (const size_t frame : {0u, 2u, 4u, 5u}) {
		SCOPED_TRACE(frame);
		Bytes bad = good;
		bad[head + frame * each + 1500] ^= 0x40;          // the top of a sample: far from what it was
		FfmpegSource src(test_files::write_file("damaged-" + std::to_string(frame) + ".flac", bad));
		// Every sample from `at` on: the file's, or nothing where the damage is (FFmpeg's reader may lose the frame beside
		// it as well); and all of them.
		const auto look = [&](size_t at) {
			const Bytes all = test_files::read_all(src);
			const size_t wide = src.format().frame_bytes(), top = wide / 2 - 2;
			EXPECT_EQ(all.size() / wide, frames - at);
			size_t silent = 0, wrong = 0, silent_elsewhere = 0;
			for (size_t i = 0; i < std::min(all.size() / wide, frames - at); ++i) {
				const uint8_t* got = all.data() + i * wide;
				const uint8_t* want = pcm.data() + (at + i) * 4;
				if (std::memcmp(got + top, want, 2) == 0 && std::memcmp(got + wide / 2 + top, want + 2, 2) == 0) continue;
				const bool nothing = std::all_of(got, got + wide, [](uint8_t x) { return x == 0; });
				++(nothing ? silent : wrong);
				const size_t block = (at + i) / 4096;
				silent_elsewhere += nothing && block + 1 != frame && block != frame && block != frame + 1;
			}
			EXPECT_EQ(wrong, 0u) << "from " << at;
			EXPECT_EQ(silent_elsewhere, 0u) << "from " << at;
			return silent;
		};
		EXPECT_GE(look(0), 990u);
		EXPECT_GE(src.damaged_frames(), 1u);
		// A jump into it, and behind it, still lands on the sample.
		for (const size_t at : {frame * 4096 + 100, (size_t)4 * 4096 + 500, (size_t)5 * 4096 + 700}) {
			ASSERT_TRUE(src.seek((double)at / 44100));
			look(at);
		}
	}
	FfmpegSource whole(test_files::write_file("undamaged.flac", good));
	test_files::read_all(whole);
	EXPECT_EQ(whole.damaged_frames(), 0u);
}

TEST(FfmpegSource, OpensFileNamesThatLookLikeUrls) {
	const Bytes pcm = noise(2 * 2 * 500, 3);
#ifdef _WIN32
	// A name there cannot hold a colon; what looks like the beginning of an address is the drive.
	const std::string whole = (test_files::temp_dir() / "C - Intro.wav").generic_string();
	for (const char* name : {whole.c_str()}) {
#else
	for (const char* name : {"01: Intro.wav", "http: not a link.wav", "concat:a|b.wav"}) {
#endif
		test_files::write_file(std::filesystem::path(name).filename().generic_string(), test_files::wav(2, 48000, 16, pcm));
		const auto before = std::filesystem::current_path();
		std::filesystem::current_path(test_files::temp_dir());
		std::unique_ptr<Source> src;
		EXPECT_NO_THROW(src = open_source({name})) << name;
		std::filesystem::current_path(before);
		ASSERT_TRUE(src) << name;
		EXPECT_EQ(test_files::read_all(*src), pcm) << name;
	}
}

TEST(FfmpegSource, RejectsWhatIsNotAudio) {
	EXPECT_THROW(open_source({test_files::write_file("text.flac", Bytes(5000, 'x'))}), SourceError);
	EXPECT_THROW(open_source({(test_files::temp_dir() / "missing.flac").generic_string()}), SourceError);
}

// Damaged files (random data where the audio was) are now and then taken by FFmpeg for one of the
// formats that have no header, only a mark that repeats. Played, that is full-scale noise on six
// channels. A file whose name says something else is refused instead.
TEST(FfmpegSource, RandomDataUnderAnotherNameIsNotPlayedAsSurroundSound) {
	// Data with the frame marks of DTS in it, as chance puts them into a large enough damaged file:
	// 16-bit big-endian DTS frames of 512 bytes with a plausible header, filled with noise.
	std::mt19937 rng(11);
	test_files::Bytes data;
	for (int frame = 0; frame < 400; ++frame) {
		const size_t start = data.size();
		// sync 7FFE8001, then: frame type 1, deficit 31, crc 0, blocks 15, frame size 511, amode 9, sfreq 13, rate 15 ...
		const uint8_t head[] = {0x7F, 0xFE, 0x80, 0x01, 0xFC, 0x3C, 0x1F, 0xF2, 0x75, 0xE0, 0x00, 0x00};
		data.insert(data.end(), head, head + sizeof head);
		while (data.size() < start + 512) data.push_back((uint8_t)rng());
	}
	const std::string as_flac = test_files::write_file("damaged.flac", data);
	const std::string as_dts = test_files::write_file("named-for-what-it-is.dts", data);
	try {
		const auto source = open_source({as_flac});
		FAIL() << "opened as " << source->codec() << " with " << source->format().channels << " channels";
	} catch (const SourceError& e) {
		const std::string why = e.what();
		// Either FFmpeg found nothing in it, or it guessed and the guess was turned down.
		EXPECT_TRUE(why.find("at a guess") != std::string::npos || why.find("cannot") != std::string::npos || why.find("no playable") != std::string::npos) << why;
	}
	// Plain random data under an audio file's name: never a source that plays.
	test_files::Bytes noise(300000);
	for (auto& b : noise) b = (uint8_t)rng();
	for (const char* name : {"noise.flac", "noise.mp3", "noise.wav", "noise.m4a", "noise.ogg", "noise.ape"}) {
		try {
			const auto source = open_source({test_files::write_file(name, noise)});
			const std::string codec = source->codec();
			EXPECT_TRUE(codec != "DTS" && codec != "AC3" && codec != "E-AC3" && codec != "TrueHD") << name << " opened as " << codec;
		} catch (const SourceError&) {
		}
	}
	// Under its own name such a stream is taken for what it says it is (whether it then decodes is
	// another matter: this data is noise).
	try {
		const auto source = open_source({as_dts});
	} catch (const SourceError& e) {
		EXPECT_EQ(std::string(e.what()).find("at a guess"), std::string::npos) << e.what();
	}
}


// A tracker's module plays as the float samples its reader renders, for as long as its score
// goes, and a jump lands where it should.
TEST(FfmpegSource, ATrackersModule) {
	if (!tracker_modules_play()) GTEST_SKIP() << "this FFmpeg is built without libopenmpt";
	const std::string path = test_files::write_file("module.mod", test_files::tracker_module());
	std::unique_ptr<Source> src = open_source({path});
	EXPECT_EQ(src->codec(), "MOD");
	EXPECT_EQ(src->format().kind, SampleKind::PCM);
	EXPECT_EQ(src->format().pcm, PcmFormat::F32);
	EXPECT_EQ(src->format().channels, 2u);
	EXPECT_NEAR(src->duration(), 1.92, 0.05);
	EXPECT_EQ(src->info().title, "Made Up Module");
	std::vector<uint8_t> all, buf(65536);
	while (size_t n = src->read(buf.data(), buf.size())) all.insert(all.end(), buf.begin(), buf.begin() + (std::ptrdiff_t)n);
	// (libopenmpt renders a little past the end of the score: the tail of the last notes.)
	const double rendered = (double)(all.size() / src->format().frame_bytes()) / src->format().rate;
	EXPECT_GE(rendered, 1.90);
	EXPECT_LE(rendered, 2.10);
	float loudest = 0;
	for (size_t i = 0; i + 4 <= all.size(); i += 4) {
		float v;
		std::memcpy(&v, all.data() + i, 4);
		loudest = std::max(loudest, std::fabs(v));
	}
	EXPECT_GT(loudest, 0.05f);   // a tone, not silence
	ASSERT_TRUE(src->seek(1.0));
	size_t after = 0;
	while (size_t n = src->read(buf.data(), buf.size())) after += n;
	EXPECT_NEAR((double)(after / src->format().frame_bytes()) / src->format().rate, rendered - 1.0, 0.01);
}
