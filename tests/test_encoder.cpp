// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/encoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>

#include "engine/file_swap.h"
#include "engine/source.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;
using test_files::Bytes;

namespace {

AudioFormat pcm(PcmFormat kind, uint32_t rate, unsigned channels, unsigned bits) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = kind;
	f.rate = rate;
	f.channels = channels;
	f.bits = bits;
	return f;
}

// A tone on each channel (each a frequency of its own), with a little noise in the lowest bits
// so that a lossless kind has every bit to keep.
Bytes tone(const AudioFormat& f, size_t frames, double amplitude = 0.5) {
	Bytes out(frames * f.frame_bytes());
	uint32_t noise = 12345;
	for (size_t i = 0; i < frames; ++i)
		for (unsigned c = 0; c < f.channels; ++c) {
			const double x = amplitude * std::sin(2 * 3.14159265358979323846 * (440.0 + 110.0 * c) * (double)i / f.rate);
			noise = noise * 1664525u + 1013904223u;
			uint8_t* at = out.data() + (i * f.channels + c) * (f.pcm == PcmFormat::S16 ? 2 : 4);
			if (f.pcm == PcmFormat::S16) {
				const auto v = (int16_t)std::lround(x * 32767.0 + (double)(noise >> 30) - 1.5);
				std::memcpy(at, &v, 2);
			} else if (f.pcm == PcmFormat::S32) {
				// The bits a sample has, at the top; nothing below them.
				const int64_t v = std::llround(x * 8388607.0) + (int64_t)(noise >> 30) - 1;
				const auto w = (int32_t)((uint32_t)(int32_t)v << (32 - f.bits));
				std::memcpy(at, &w, 4);
			} else {
				const auto v = (float)x;
				std::memcpy(at, &v, 4);
			}
		}
	return out;
}

struct Back {
	AudioFormat format;
	Bytes audio;
};

Back encoded_and_read(const fs::path& path, const AudioFormat& f, const Bytes& audio, const EncodeOptions& options) {
	{
		Encoder e(path.generic_string(), f, options);
		// In pieces that do not end on a frame, as a chain of stages hands them out.
		for (size_t at = 0; at < audio.size(); at += 9999) e.write(audio.data() + at, std::min<size_t>(9999, audio.size() - at));
		e.finish();
	}
	TrackRef ref;
	ref.path = path.generic_string();
	const std::unique_ptr<Source> source = open_source(ref);
	return {source->format(), test_files::read_all(*source)};
}

// The level of the audio as float, in dB against full scale, and how many frames it has.
double level_db(const AudioFormat& f, const Bytes& audio, size_t from_frame = 0) {
	double sum = 0;
	size_t n = 0;
	const size_t bytes = f.pcm == PcmFormat::S16 ? 2 : 4;
	for (size_t at = from_frame * f.frame_bytes(); at + bytes <= audio.size(); at += bytes, ++n) {
		double x;
		if (f.pcm == PcmFormat::S16) {
			int16_t v;
			std::memcpy(&v, audio.data() + at, 2);
			x = v / 32768.0;
		} else if (f.pcm == PcmFormat::S32) {
			int32_t v;
			std::memcpy(&v, audio.data() + at, 4);
			x = v / 2147483648.0;
		} else {
			float v;
			std::memcpy(&v, audio.data() + at, 4);
			x = v;
		}
		sum += x * x;
	}
	return 10 * std::log10(sum / (double)std::max<size_t>(1, n));
}

}  // namespace

// FLAC, ALAC and WAV give back every sample that went in, 16 and 24 bits, two channels and six,
// whatever the length.
TEST(Encoder, TheLosslessKindsGiveBackEverySample) {
	const fs::path dir = test_files::temp_dir() / "encoder-lossless";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const AudioFormat cd = pcm(PcmFormat::S16, 44100, 2, 16), hires = pcm(PcmFormat::S32, 96000, 6, 24);
	for (const EncodeAs as : {EncodeAs::Flac, EncodeAs::Alac, EncodeAs::Wav}) {
		if (!can_encode(as)) continue;
		const EncodeKind& kind = encode_kind(as);
		for (const AudioFormat& f : {cd, hires}) {
			SCOPED_TRACE(std::string(kind.name) + " " + f.describe());
			const Bytes audio = tone(f, (size_t)f.rate * 13 / 10 + 17);
			const Back back = encoded_and_read(dir / ("a" + std::to_string(f.bits) + kind.ending), f, audio, {as});
			EXPECT_EQ(back.format.rate, f.rate);
			EXPECT_EQ(back.format.channels, f.channels);
			EXPECT_EQ(back.format.pcm, f.pcm);
			EXPECT_EQ(back.format.bits, f.bits);
			ASSERT_EQ(back.audio.size(), audio.size());
			EXPECT_TRUE(back.audio == audio);
		}
	}
}

// Opus, AAC and MP3 keep the level of a tone and its length to the frame: the encoders' own
// delays are said in the file, and FFmpeg's readers take them out again.
TEST(Encoder, TheLossyKindsKeepLevelAndLength) {
	const fs::path dir = test_files::temp_dir() / "encoder-lossy";
	fs::remove_all(dir);
	fs::create_directories(dir);
	for (const EncodeAs as : {EncodeAs::Opus, EncodeAs::Aac, EncodeAs::Mp3}) {
		if (!can_encode(as)) continue;
		const EncodeKind& kind = encode_kind(as);
		SCOPED_TRACE(kind.name);
		const AudioFormat f = pcm(PcmFormat::F32, as == EncodeAs::Opus ? 48000 : 44100, 2, 24);
		const size_t frames = (size_t)f.rate * 2 + 333;
		const Bytes audio = tone(f, frames);
		const Back back = encoded_and_read(dir / (std::string("a") + kind.ending), f, audio, {as});
		EXPECT_EQ(back.format.rate, f.rate);
		EXPECT_EQ(back.format.channels, 2u);
		const size_t got = back.audio.size() / back.format.frame_bytes();
		EXPECT_EQ(got, frames);
		EXPECT_NEAR(level_db(back.format, back.audio), level_db(f, audio), 0.05);
	}
}

// What a kind cannot keep is refused with the reason, and a file that was not finished is not
// left behind.
TEST(Encoder, WhatAKindCannotKeepIsRefusedAndNoHalfFileStays) {
	const fs::path dir = test_files::temp_dir() / "encoder-refused";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const std::string path = (dir / "a.flac").generic_string();
	EXPECT_THROW(Encoder(path, pcm(PcmFormat::F32, 44100, 2, 24), {EncodeAs::Flac}), std::runtime_error);
	EXPECT_THROW(Encoder(path, pcm(PcmFormat::S32, 44100, 2, 32), {EncodeAs::Flac}), std::runtime_error);
	if (can_encode(EncodeAs::Mp3)) EXPECT_THROW(Encoder((dir / "a.mp3").generic_string(), pcm(PcmFormat::F32, 44100, 6, 24), {EncodeAs::Mp3}), std::runtime_error);
	EXPECT_FALSE(fs::exists(path));
	{
		const AudioFormat f = pcm(PcmFormat::S16, 44100, 2, 16);
		Encoder e(path, f, {EncodeAs::Flac});
		const Bytes audio = tone(f, 50000);
		e.write(audio.data(), audio.size());
		EXPECT_TRUE(fs::exists(path));
	}
	EXPECT_FALSE(fs::exists(path)) << "not finished: removed";
	if (can_encode(EncodeAs::Opus)) {
		const std::vector<uint32_t> rates = encode_rates(EncodeAs::Opus);
		EXPECT_FALSE(rates.empty());
		EXPECT_EQ(rates.back(), 48000u);
	}
	EXPECT_TRUE(encode_rates(EncodeAs::Flac).empty()) << "any rate";
	ASSERT_NE(encode_kind("mp3"), nullptr);
	EXPECT_EQ(encode_kind("mp3")->as, EncodeAs::Mp3);
	EXPECT_EQ(encode_kind("ogg"), nullptr);
}

#ifdef __GLIBC__
// A file whose disk refuses one jump, or one write: the containers' writers go back to the head at the end, and not
// each of them asks what became of that, so that what was meant for the head was written where the file ended.
TEST(Encoder, AJumpOrAWriteThatFailedIsNotPassedOver) {
	struct Disk {
		std::string bytes;
		off64_t at = 0;
		int jumps = 0, writes = 0, bad_jump = 0, bad_write = 0;
		bool failed = false;
	};
	cookie_io_functions_t io = {};
	io.write = [](void* cookie, const char* data, size_t n) -> ssize_t {
		auto& d = *static_cast<Disk*>(cookie);
		if (++d.writes == d.bad_write) return d.failed = true, errno = EIO, 0;
		if (d.bytes.size() < (size_t)d.at + n) d.bytes.resize((size_t)d.at + n);
		d.bytes.replace((size_t)d.at, n, data, n);
		d.at += (off64_t)n;
		return (ssize_t)n;
	};
	io.seek = [](void* cookie, off64_t* offset, int whence) -> int {
		auto& d = *static_cast<Disk*>(cookie);
		if (++d.jumps == d.bad_jump) return d.failed = true, errno = EIO, -1;
		d.at = *offset + (whence == SEEK_SET ? 0 : whence == SEEK_CUR ? d.at : (off64_t)d.bytes.size());
		*offset = d.at;
		return 0;
	};
	for (const EncodeKind& kind : encode_kinds()) {
		if (!can_encode(kind.as)) continue;
		SCOPED_TRACE(kind.name);
		const AudioFormat in = pcm(kind.lossless ? PcmFormat::S16 : PcmFormat::F32, 48000, 2, kind.lossless ? 16 : 24);
		const Bytes audio = tone(in, 48000);
		// True: it said that the file is good.
		const auto good = [&](Disk& disk) {
			std::FILE* file = fopencookie(&disk, "w+b", io);
			EXPECT_NE(file, nullptr);
			bool ok = true;
			try {
				Encoder encoder(file, in, EncodeOptions{kind.as, 0});
				encoder.write(audio.data(), audio.size());
				encoder.finish();
			} catch (const std::exception&) {
				ok = false;
			}
			return std::fclose(file) == 0 && ok;
		};
		Disk whole;
		ASSERT_TRUE(good(whole));
		for (int n = 1; n <= std::min(whole.jumps, 60); ++n) {
			Disk disk;
			disk.bad_jump = n;
			if (good(disk) && disk.failed) EXPECT_EQ(disk.bytes, whole.bytes) << "jump " << n << " of " << whole.jumps << " failed without a word";
		}
		for (int n = 1; n <= whole.writes; n += 1 + whole.writes / 40) {
			Disk disk;
			disk.bad_write = n;
			EXPECT_FALSE(good(disk) && disk.failed && disk.bytes != whole.bytes) << "write " << n << " of " << whole.writes;
		}
	}
}
#endif

// Channels that come in an order of their own go into the file in the order its kind keeps, each
// under the name of its loudspeaker.
TEST(Encoder, EachChannelInItsPlace) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP();
	const fs::path dir = test_files::temp_dir() / "encoder-channels";
	fs::remove_all(dir);
	fs::create_directories(dir);
	AudioFormat f = pcm(PcmFormat::S16, 48000, 6, 16);
	f.layout = {Channel::FL, Channel::FR, Channel::SL, Channel::SR, Channel::FC, Channel::LFE};
	const Bytes audio = tone(f, 30000);
	const Back back = encoded_and_read(dir / "six.flac", f, audio, {EncodeAs::Flac});
	ASSERT_EQ(back.format.channels, 6u);
	ASSERT_EQ(back.audio.size(), audio.size());
	for (unsigned c = 0; c < 6; ++c) {
		// Where the loudspeaker of input channel c is in the file.
		unsigned at = 6;
		for (unsigned k = 0; k < 6; ++k)
			if (back.format.speakers()[k] == f.layout[c]) at = k;
		ASSERT_LT(at, 6u) << channel_name(f.layout[c]) << " is not in the file";
		bool same = true;
		for (size_t i = 0; i < 30000 && same; ++i) same = std::memcmp(back.audio.data() + (i * 6 + at) * 2, audio.data() + (i * 6 + c) * 2, 2) == 0;
		EXPECT_TRUE(same) << channel_name(f.layout[c]);
	}
	EXPECT_EQ(back.format.speakers()[2], Channel::FC) << "FLAC's order: FL FR FC LFE, then the surrounds";
}
