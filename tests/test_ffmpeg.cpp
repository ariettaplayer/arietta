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

#include "dolby_test_frames.h"
#include "engine/bitstream_source.h"
#include "engine/encoder.h"
#include "engine/ffmpeg_source.h"
#include "engine/source.h"
#include "ogg_flac.h"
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

// The same in FLAC in Ogg, whose reader counts a packet's time back from its page and was up to half a
// second off after a jump: its frames say themselves which they are.
TEST(FfmpegSource, SeeksToTheSampleInOggToo) {
	const int rate = 44100;
	std::vector<int16_t> pcm;
	std::mt19937 noise(5);
	for (int i = 0; i < rate * 40; ++i) {
		pcm.push_back((int16_t)(noise() % 2000));               // (so that a second takes some hundred kilobytes, as music does)
		pcm.push_back((int16_t)(i / 4));
	}
	const Bytes file = test_files::ogg_flac(pcm, rate);
	if (file.empty()) GTEST_SKIP() << "this FFmpeg writes no FLAC in Ogg";
	auto src = open_source({test_files::write_file("blocks.oga", file)});
	EXPECT_NEAR(src->duration(), 40.0, 0.01);
	for (double seconds : {29.095, 0.05, 12.3456, 39.9, 0.0, 1.0, 21.5}) {
		ASSERT_TRUE(src->seek(seconds)) << seconds;
		const auto wanted = (size_t)std::llround(seconds * rate);
		std::vector<int16_t> got(2 * 3000);
		ASSERT_EQ(src->read((uint8_t*)got.data(), got.size() * 2), got.size() * 2) << seconds;
		EXPECT_TRUE(std::equal(got.begin(), got.end(), pcm.begin() + (long)wanted * 2)) << seconds;
	}
}

// Bare DTS at 44.1 kHz: its reader gives a frame a whole number of ticks, a little less than it lasts. The
// tracks of a sheet over such a file meet without a gap all the same, decoded and as bursts.
TEST(FfmpegSource, BareDtsCountsItsFramesWhole) {
	const std::vector<Bytes> frames = dolby_test::dts_cd_frames(90.0, 31);
	if (frames.empty()) GTEST_SKIP() << "this FFmpeg writes no DTS";
	Bytes body;
	for (const Bytes& f : frames) body.insert(body.end(), f.begin(), f.end());
	const std::string path = test_files::write_file("album.dts", body);
	const std::unique_ptr<Source> whole = open_source({path});
	ASSERT_EQ(whole->format().rate, 44100u);
	const Bytes expected = test_files::read_all(*whole);
	Bytes joined;
	const double cuts[] = {0, 30.0, 70.0, 0};
	for (int i = 0; i < 3; ++i) {
		TrackRef part{path, i};
		part.from = cuts[i];
		part.to = cuts[i + 1];
		const std::unique_ptr<Source> src = open_source(part);
		const Bytes piece = test_files::read_all(*src);
		joined.insert(joined.end(), piece.begin(), piece.end());
	}
	const size_t frame = whole->format().frame_bytes();
	EXPECT_LE(std::abs((long)joined.size() - (long)expected.size()), (long)frame) << (double)((long)joined.size() - (long)expected.size()) / (double)frame << " samples";
	TrackRef part{path, 1};
	part.from = 70.0;
	const std::unique_ptr<Source> src = open_source(part);
	Bytes got(frame * 1000);
	ASSERT_EQ(src->read(got.data(), got.size()), got.size());
	const size_t at = (size_t)(70 * 44100) * frame;
	// (Decoded after a run-up the floats are the straight decode's to the last bits.)
	double off = 0;
	for (size_t i = 0; i < got.size(); i += 4) {
		float a, b;
		std::memcpy(&a, got.data() + i, 4);
		std::memcpy(&b, expected.data() + at + i, 4);
		off = std::max(off, (double)std::fabs(a - b));
	}
	EXPECT_LT(off, 1e-4);
	// As bursts, the track begins with the frame that begins at or after its place.
	const std::unique_ptr<Source> bursts = open_bitstream(part, *src);
	Bytes burst(2048);
	ASSERT_EQ(bursts->read(burst.data(), burst.size()), burst.size());
	const size_t n = (size_t)std::ceil(70.0 * 44100 / 512);
	const auto is_frame = [&](size_t f) {
		for (size_t skip = 0; skip <= 8; skip += 8) {
			bool same = true;
			for (size_t i = 0; i + 1 < 1700 && same; i += 2) same = burst[skip + i] == frames[f][i + 1] && burst[skip + i + 1] == frames[f][i];
			if (same) return true;
		}
		return false;
	};
	EXPECT_TRUE(is_frame(n)) << "not frame " << n;
}

// MP3 at the low rates of talk: the file's beginning, and any place in it, is the same after a jump as read straight.
// (The first packet was left out after a jump to the beginning, and small frames hold their sound in many before them.)
TEST(FfmpegSource, AnMp3OfALowRateIsTheSameAfterAJump) {
	if (!can_encode(EncodeAs::Mp3)) GTEST_SKIP() << "this FFmpeg has no MP3 encoder";
	for (const uint32_t rate : {16000u, 22050u, 24000u, 44100u})
		for (const unsigned kbps : {8u, 24u, 64u}) {
			if (rate == 44100 && kbps < 32) continue;
			SCOPED_TRACE(std::to_string(rate) + " Hz, " + std::to_string(kbps) + " kbit/s");
			AudioFormat f;
			f.kind = SampleKind::PCM;
			f.rate = rate;
			f.channels = 1;
			f.bits = 16;
			f.pcm = PcmFormat::S16;
			std::mt19937 noise(17);
			Bytes pcm((size_t)rate * 12 * 2);
			double low = 0;
			for (size_t i = 0; i < pcm.size(); i += 2) {
				low = 0.9 * low + 0.1 * ((double)(noise() % 60000) - 30000);
				const auto v = (int16_t)(low * (i / 2 / (rate / 2) % 3 == 0 ? 0.2 : 1));     // (louder and quieter: more of it saved up)
				std::memcpy(&pcm[i], &v, 2);
			}
			const std::string path = (test_files::temp_dir() / "low-rate.mp3").generic_string();
			{
				Encoder encoder(path, f, {EncodeAs::Mp3, kbps});
				encoder.write(pcm.data(), pcm.size());
				encoder.finish();
			}
			FfmpegSource src(path);
			const Bytes whole = test_files::read_all(src);
			const size_t frame = src.format().frame_bytes();
			for (const double at : {0.0, 0.0, 3.21987, 0.02, 0.7, 8.5, 0.0, 6.0001}) {
				ASSERT_TRUE(src.seek(at));
				Bytes part(frame * rate);
				part.resize(src.read(part.data(), part.size()));
				ASSERT_EQ(part.size(), frame * rate);
				const size_t from = (size_t)std::llround(at * rate) * frame;
				size_t wrong = 0;
				for (size_t i = 0; i < part.size(); i += frame) wrong += std::memcmp(&part[i], &whole[from + i], frame) != 0;
				EXPECT_EQ(wrong, 0u) << "at " << at;
			}
		}
}

// The same for formats the tests cannot write themselves (Vorbis, Opus, AAC, WMA ...): after a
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

// A decoder told to forget what it decoded may keep something of it (Speex, AMR, G.722): the file's beginning came
// otherwise after a jump back to it than at first. (G.722, since any bytes are sound in it: nothing to encode.)
TEST(FfmpegSource, AJumpToTheBeginningIsTheBeginning) {
	Bytes wav = {'R', 'I', 'F', 'F'}, sound(40000);
	std::mt19937 noise(3);
	for (uint8_t& b : sound) b = (uint8_t)noise();
	test_files::put_le(wav, 36 + sound.size(), 4);
	for (const char c : std::string("WAVEfmt ")) wav.push_back((uint8_t)c);
	for (const auto& [value, bytes] : {std::pair{16u, 4u}, {0x028Fu, 2u}, {1u, 2u}, {16000u, 4u}, {8000u, 4u}, {1u, 2u}, {8u, 2u}}) test_files::put_le(wav, value, bytes);
	for (const char c : std::string("data")) wav.push_back((uint8_t)c);
	test_files::put_le(wav, sound.size(), 4);
	wav.insert(wav.end(), sound.begin(), sound.end());
	std::unique_ptr<FfmpegSource> src;
	try {
		src = std::make_unique<FfmpegSource>(test_files::write_file("speech.wav", wav));
	} catch (const SourceError& e) {
		GTEST_SKIP() << "this FFmpeg has no G.722: " << e.what();
	}
	const Bytes all = test_files::read_all(*src);
	ASSERT_GT(all.size(), 60000u);
	for (int i = 0; i < 2; ++i) {
		ASSERT_TRUE(src->seek(0));
		EXPECT_TRUE(test_files::read_all(*src) == all);
	}
}

// A FLAC file cut off (a copy that was not finished, a disk that was full), or with frames gone from its middle: what is
// there is heard at its own time, and what is not is silence and said. Its last frame has no time from FFmpeg's reader,
// and was taken for the one the file ends with: up to 65,535 samples of silence came before sound that was whole.
TEST(FfmpegSource, AFlacFileWithFramesMissingKeepsItsSoundInPlace) {
	const size_t blocks = 30, block = 4096, each = block * 4 + 10;
	Bytes pcm(blocks * block * 4);
	for (size_t i = 0; i < blocks * block; ++i) {
		const int16_t v = (int16_t)((i / block + 1) * 256 + i % 200);
		for (const size_t at : {i * 4, i * 4 + 2}) {
			pcm[at] = (uint8_t)v;
			pcm[at + 1] = (uint8_t)(v >> 8);
		}
	}
	const Bytes good = test_files::flac_verbatim(2, 44100, pcm);
	struct Missing {
		size_t from, count, more;             // blocks, and bytes of the one before them
	};
	std::vector<Missing> cases{{0, 0, 0}, {12, 3, 0}, {12, 17, 0}, {28, 1, 0}};
	for (const size_t cut : {1u, 2u, 3u, 10u, 16u, 17u, 28u})
		for (const size_t more : {0u, 3u, 5000u}) cases.push_back({blocks - cut, cut, more});
	for (const Missing& m : cases) {
		SCOPED_TRACE(std::to_string(m.count) + " from " + std::to_string(m.from) + ", and " + std::to_string(m.more) + " bytes");
		Bytes file = good;
		const size_t head = good.size() - blocks * each;
		file.erase(file.begin() + (ptrdiff_t)(head + m.from * each - m.more), file.begin() + (ptrdiff_t)(head + (m.from + m.count) * each));
		FfmpegSource src(test_files::write_file("frames-gone.flac", file));
		const auto look = [&](size_t at) {
			const Bytes all = test_files::read_all(src);
			const size_t wide = src.format().frame_bytes(), top = wide / 2 - 2;
			ASSERT_EQ(all.size() / wide, blocks * block - at);
			size_t wrong = 0, lost = 0;
			for (size_t i = at; i < blocks * block; ++i) {
				const uint8_t* got = all.data() + (i - at) * wide;
				const bool there = i / block < m.from - (m.more > 0) || i / block >= m.from + m.count;
				const bool right = std::memcmp(got + top, pcm.data() + i * 4, 2) == 0, nothing = std::all_of(got, got + wide, [](uint8_t x) { return x == 0; });
				wrong += !right && !nothing;
				lost += there && !right;
			}
			EXPECT_EQ(wrong, 0u) << "from " << at;
			EXPECT_EQ(lost, 0u) << "from " << at;
		};
		look(0);
		EXPECT_EQ(src.damaged_frames() > 0, m.count > 0);
		for (const size_t at : {block * 5 + 7, block * 11 + 2000, block * 13 + 1, block * 26 + 100, block * 29 + 4000}) {
			ASSERT_TRUE(src.seek((double)at / 44100));
			look(at);
		}
	}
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

// Every size after it is worked out from the rate: 2 GHz in eight channels asked for gigabytes at once.
TEST(FfmpegSource, ARateNoMusicHasIsRefused) {
	const test_files::Bytes sound(96000, 3);
	for (const uint32_t rate : {2000000000u, 50000000u, 4000000u})
		EXPECT_THROW(FfmpegSource(test_files::write_file("rate-of-nothing.wav", test_files::wav(2, rate, 16, sound))), SourceError) << rate;
	for (const uint32_t rate : {8000u, 768000u, 1536000u})
		EXPECT_EQ(FfmpegSource(test_files::write_file("rate-of-music.wav", test_files::wav(2, rate, 16, sound))).format().rate, rate);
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
