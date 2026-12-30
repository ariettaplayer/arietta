// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Coded audio carried in the samples of PCM files (carried.h): DTS CDs ripped to FLAC, captures
// of a digital output. Found, decoded, handed to a receiver, and never played as samples.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>

#include "dolby_test_frames.h"
#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/carried.h"
#include "engine/ffmpeg_source.h"
#include "engine/source.h"
#include "test_files.h"

using namespace arietta;
using dolby_test::Bytes;

namespace {

// DTS in 16-bit words, one a sample (the sample's value is the word).
Bytes as_words(const std::vector<Bytes>& frames, bool turned = false) {
	Bytes out;
	for (const Bytes& f : frames)
		for (size_t i = 0; i + 1 < f.size(); i += 2) {
			out.push_back(turned ? f[i] : f[i + 1]);
			out.push_back(turned ? f[i + 1] : f[i]);
		}
	if (out.size() % 4) out.insert(out.end(), 2, 0);
	return out;
}

Bytes bursts_of(Coding coding, const std::vector<Bytes>& frames) {
	BurstPacker packer(coding);
	Bytes out;
	for (const Bytes& f : frames) packer.put(f.data(), f.size(), out);
	packer.finish(out);
	return out;
}

std::vector<int16_t> samples(const Bytes& b) {
	std::vector<int16_t> s(b.size() / 2);
	for (size_t i = 0; i < s.size(); ++i) s[i] = (int16_t)(uint16_t)(b[2 * i] | b[2 * i + 1] << 8);
	return s;
}

Carried found(const Bytes& b, uint32_t rate) {
	const std::vector<int16_t> s = samples(b);
	return find_carried(s.data(), s.size(), rate);
}

Bytes everything(Source& src) {
	Bytes all;
	uint8_t piece[12000];
	for (size_t n; (n = src.read(piece, sizeof piece)) > 0;) all.insert(all.end(), piece, piece + n);
	return all;
}

std::vector<Bytes> cd_frames(double seconds, unsigned seed) { return dolby_test::dts_cd_frames(seconds, seed); }

}  // namespace

// Every way of carrying is found, in either byte order; music, noise, silence and a stream of
// another rate than the file's are not.
TEST(Carried, FoundWhereItIsAndNowhereElse) {
	const std::vector<Bytes> cd = cd_frames(1.0, 1);
	ASSERT_EQ(cd[0].size(), 1792u);
	for (const bool turned : {false, true}) {
		Carried c = found(dolby_test::dts_cd(cd, turned), 44100);
		EXPECT_EQ(c.carriage, Carriage::Dts14) << turned;
		EXPECT_EQ(c.turned, turned);
		EXPECT_EQ(c.coding, Coding::Dts);
		EXPECT_EQ(c.rate, 44100u);
		const std::vector<Bytes> dvd = dolby_test::dts_frames(1.0, 2, 48000, 6, 1536000);    // 2048 bytes: 512 samples of 16-bit words
		c = found(as_words(dvd, turned), 48000);
		EXPECT_EQ(c.carriage, Carriage::Dts16) << turned;
		EXPECT_EQ(c.turned, turned);
		EXPECT_EQ(found(as_words(dvd, turned), 44100).carriage, Carriage::None);          // its frames say 48 kHz
	}
	{
		const Bytes ac3 = bursts_of(Coding::Ac3, dolby_test::frames(false, 1.0, 3));
		const Carried c = found(ac3, 48000);
		EXPECT_EQ(c.carriage, Carriage::Bursts);
		EXPECT_EQ(c.coding, Coding::Ac3);
		const Carried d = found(bursts_of(Coding::Dts, dolby_test::dts_frames(1.0, 4, 44100)), 44100);
		EXPECT_EQ(d.carriage, Carriage::Bursts);
		EXPECT_EQ(d.coding, Coding::Dts);
	}
	// Begun after some silence (a track of a disc ripped with its pause before it).
	Bytes late(44100 * 4 / 2, 0);
	const Bytes cd_bytes = dolby_test::dts_cd(cd);
	late.insert(late.end(), cd_bytes.begin(), cd_bytes.end());
	EXPECT_EQ(found(late, 44100).carriage, Carriage::Dts14);
	// Begun in the middle of a frame (a track of a disc ripped to a file each).
	const Bytes cut(cd_bytes.begin() + 1000, cd_bytes.end());
	EXPECT_EQ(found(cut, 44100).carriage, Carriage::Dts14);
	// Not: noise, a tone, silence, two frames only.
	std::mt19937 rng(5);
	Bytes noise(44100 * 4);
	for (uint8_t& b : noise) b = (uint8_t)rng();
	EXPECT_EQ(found(noise, 44100).carriage, Carriage::None);
	Bytes tone;
	for (int i = 0; i < 44100 * 2; ++i) {
		const int16_t v = (int16_t)(30000 * std::sin(i * 0.05));
		tone.push_back((uint8_t)v);
		tone.push_back((uint8_t)((uint16_t)v >> 8));
	}
	EXPECT_EQ(found(tone, 44100).carriage, Carriage::None);
	EXPECT_EQ(found(Bytes(44100 * 4, 0), 44100).carriage, Carriage::None);
	EXPECT_EQ(found(dolby_test::dts_cd({cd[0], cd[1]}), 44100).carriage, Carriage::None);
	// Noise with sync words strewn in: still nothing.
	for (int k = 0; k < 300; ++k) {
		const size_t at = (rng() % (noise.size() / 2 - 4)) * 2;
		const uint16_t sync[3][2] = {{0x7FFE, 0x8001}, {0x1FFF, 0xE800}, {0xF872, 0x4E1F}};
		const auto& w = sync[k % 3];
		noise[at] = (uint8_t)w[0];
		noise[at + 1] = (uint8_t)(w[0] >> 8);
		noise[at + 2] = (uint8_t)w[1];
		noise[at + 3] = (uint8_t)(w[1] >> 8);
	}
	EXPECT_EQ(found(noise, 44100).carriage, Carriage::None);
}

// The stream comes out as a file of it holds it, however the samples come in pieces: the frames
// of 14-bit words (also where a frame's last word has bits to spare), of 16-bit words, and in bursts.
TEST(Carried, TheStreamComesOutAsAFileHoldsIt) {
	std::mt19937 rng(6);
	const auto through = [&](const Carried& c, const Bytes& b) {
		const std::vector<int16_t> s = samples(b);
		Uncarrier u(c);
		Bytes out;
		for (size_t at = 0; at < s.size();) {
			const size_t n = std::min<size_t>(1 + rng() % 3000, s.size() - at);
			u.put(s.data() + at, n, out);
			at += n;
		}
		EXPECT_EQ(u.passed_over(), 0u);
		return out;
	};
	const std::vector<Bytes> cd = cd_frames(1.0, 7);
	const std::vector<Bytes> spare = dolby_test::dts_frames(1.0, 8, 44100);       // 768 kbit/s: frames of 1114 bytes, 637 words
	for (const bool turned : {false, true}) {
		EXPECT_EQ(through({Carriage::Dts14, turned, Coding::Dts, 44100}, dolby_test::dts_cd(cd, turned)), dolby_test::joined(cd));
		EXPECT_EQ(through({Carriage::Dts14, turned, Coding::Dts, 44100}, dolby_test::dts_cd(spare, turned)), dolby_test::joined(spare));
	}
	const std::vector<Bytes> dvd = dolby_test::dts_frames(1.0, 9, 48000, 6, 1536000);
	EXPECT_EQ(through({Carriage::Dts16, false, Coding::Dts, 48000}, as_words(dvd)), dolby_test::joined(dvd));
	const std::vector<Bytes> ac3 = dolby_test::frames(false, 1.0, 10);
	EXPECT_EQ(through({Carriage::Bursts, false, Coding::Ac3, 48000}, bursts_of(Coding::Ac3, ac3)), dolby_test::joined(ac3));
}

// A DTS CD ripped to FLAC is decoded: its channels as FFmpeg's decoder makes them of the same
// frames in a file of DTS, never the samples as they stand.
TEST(Carried, AFlacOfADtsCdIsDecoded) {
	const std::vector<Bytes> cd = cd_frames(3.0, 11);
	const std::string flac = test_files::write_file("dts-cd.flac", test_files::flac_verbatim(2, 44100, dolby_test::dts_cd(cd)));
	const std::string dts = test_files::write_file("dts-cd.dts", dolby_test::joined(cd));
	const std::unique_ptr<Source> src = open_source({flac});
	EXPECT_EQ(src->format().kind, SampleKind::PCM);
	EXPECT_EQ(src->format().pcm, PcmFormat::F32);
	EXPECT_EQ(src->format().channels, 6u);
	EXPECT_EQ(src->format().rate, 44100u);
	EXPECT_EQ(src->codec(), "DTS in FLAC");
	const CodedStream coded = src->coded_stream();
	EXPECT_EQ(coded.coding, Coding::Dts);
	EXPECT_TRUE(coded.carried);
	EXPECT_EQ(coded.channels, 6u);
	const std::unique_ptr<Source> reference = open_source({dts});
	EXPECT_EQ(reference->format().channels, 6u);
	EXPECT_EQ(src->format().layout, reference->format().layout);
	const Bytes heard = everything(*src);
	const Bytes expected = everything(*reference);
	EXPECT_EQ(heard.size(), cd.size() * 512 * 6 * 4);
	EXPECT_EQ(heard, expected);
	EXPECT_EQ(src->damaged_frames(), 0u);
	// A jump, to the sample: what comes after it is what a straight decode has there.
	for (const double place : {1.0, 0.0371, 2.5}) {
		ASSERT_TRUE(src->seek(place));
		const Bytes rest = everything(*src);
		const size_t skipped = (size_t)std::llround(place * 44100) * 6 * 4;
		ASSERT_EQ(rest.size(), expected.size() - skipped) << place;
		EXPECT_TRUE(std::equal(rest.begin(), rest.end(), expected.begin() + (std::ptrdiff_t)skipped)) << place;
	}
}

// A file whose first frame begins later than the file (the pause before a track, a track cut out
// of a disc in the middle of a frame): silence until it begins, so that every sound keeps its time.
TEST(Carried, EverySoundAtItsTime) {
	const std::vector<Bytes> cd = cd_frames(2.0, 15);
	const Bytes body = dolby_test::dts_cd(cd);
	const std::unique_ptr<Source> reference = open_source({test_files::write_file("dts-cd-3.dts", dolby_test::joined(cd))});
	const Bytes expected = everything(*reference);
	const size_t frame = 6 * 4;
	// Three and a half seconds of digital silence before it: more than is looked at of sound.
	const size_t pause = 44100 * 7 / 2;
	Bytes late(pause * 4, 0);
	late.insert(late.end(), body.begin(), body.end());
	const std::unique_ptr<Source> a = open_source({test_files::write_file("dts-cd-late.flac", test_files::flac_verbatim(2, 44100, late))});
	const Bytes heard = everything(*a);
	ASSERT_EQ(heard.size(), pause * frame + expected.size());
	EXPECT_TRUE(std::all_of(heard.begin(), heard.begin() + (std::ptrdiff_t)(pause * frame), [](uint8_t b) { return b == 0; }));
	EXPECT_TRUE(std::equal(expected.begin(), expected.end(), heard.begin() + (std::ptrdiff_t)(pause * frame)));
	// Begun 500 words into the first frame: the second begins 524 words (262 frames of the PCM) in.
	const Bytes cut(body.begin() + 1000, body.end());
	const std::unique_ptr<Source> b = open_source({test_files::write_file("dts-cd-cut.flac", test_files::flac_verbatim(2, 44100, cut))});
	const Bytes rest = everything(*b);
	ASSERT_EQ(rest.size(), 262 * frame + expected.size() - 512 * frame);
	EXPECT_TRUE(std::all_of(rest.begin(), rest.begin() + 262 * frame, [](uint8_t c) { return c == 0; }));
	// The decoder begins at the second frame, cold: from the third on it is the straight decode.
	EXPECT_TRUE(std::equal(rest.begin() + (262 + 512) * frame, rest.end(), expected.begin() + 1024 * frame));
}

namespace {
// A source that counts how often it is read, around another.
class Counted final : public Source {
public:
	explicit Counted(std::unique_ptr<Source> s) : s_(std::move(s)) {}
	const AudioFormat& format() const override { return s_->format(); }
	std::string codec() const override { return s_->codec(); }
	const TrackInfo& info() const override { return s_->info(); }
	double duration() const override { return s_->duration(); }
	size_t read(uint8_t* dst, size_t max) override {
		++reads;
		return s_->read(dst, max);
	}
	bool seek(double seconds) override { return s_->seek(seconds); }
	int reads = 0;

private:
	std::unique_ptr<Source> s_;
};
}  // namespace

// After a jump into a long stretch without frames, the silence is given as the stretch is read,
// a piece at a time, and the frames after it come at their own time. Until 2026-12-11 the whole
// stretch was read in one call of read() (the player's loop did not come round meanwhile), and
// then given as one block of silence: two minutes of six channels are 127 MB, 70 minutes 4.4 GB
// (the readers' second pass of the audit of 2026-12-11).
TEST(Carried, AJumpIntoALongStretchWithoutFramesGivesItsSilenceAsItGoes) {
	const Bytes first = dolby_test::dts_cd(cd_frames(3.0, 21));
	const std::vector<Bytes> late_frames = cd_frames(1.0, 22);
	const Bytes late = dolby_test::dts_cd(late_frames);
	// Two minutes of quiet noise, which no sync word can be made of.
	Bytes pcm = first;
	std::mt19937 noise(7);
	std::uniform_int_distribution<int> quiet(-900, 900);
	const size_t gap = 44100 * 120;
	for (size_t i = 0; i < gap * 2; ++i) {
		const auto v = (uint16_t)(int16_t)quiet(noise);
		pcm.push_back((uint8_t)v);
		pcm.push_back((uint8_t)(v >> 8));
	}
	const size_t late_at = pcm.size() / 4;   // in frames of the PCM
	pcm.insert(pcm.end(), late.begin(), late.end());
	const std::string path = test_files::write_file("dts-cd-gap.flac", test_files::flac_verbatim(2, 44100, pcm));
	auto counted = std::make_unique<Counted>(std::make_unique<FfmpegSource>(path));
	Counted* reads = counted.get();
	const std::unique_ptr<Source> src = uncarry(std::move(counted));
	ASSERT_EQ(src->format().channels, 6u);
	const size_t frame = 6 * 4;
	ASSERT_TRUE(src->seek(10.0));
	reads->reads = 0;
	std::vector<uint8_t> piece(4096 * frame);
	ASSERT_EQ(src->read(piece.data(), piece.size()), piece.size());
	EXPECT_TRUE(std::all_of(piece.begin(), piece.end(), [](uint8_t b) { return b == 0; }));
	EXPECT_LT(reads->reads, 8);
	// The rest: silence to the late frames, which begin on their own sample, as they decode alone.
	const std::unique_ptr<Source> reference = open_source({test_files::write_file("dts-cd-gap-late.dts", dolby_test::joined(late_frames))});
	const Bytes expected = everything(*reference);
	size_t silent = 4096, n = 0, longest = 0;
	Bytes heard;
	while ((n = src->read(piece.data(), piece.size())) > 0) {
		longest = std::max(longest, n);
		heard.insert(heard.end(), piece.begin(), piece.begin() + (std::ptrdiff_t)n);
	}
	EXPECT_LE(longest, piece.size());
	const size_t before = late_at - 441000 - silent;
	ASSERT_EQ(heard.size(), before * frame + expected.size());
	EXPECT_TRUE(std::all_of(heard.begin(), heard.begin() + (std::ptrdiff_t)(before * frame), [](uint8_t b) { return b == 0; }));
	EXPECT_TRUE(std::equal(expected.begin(), expected.end(), heard.begin() + (std::ptrdiff_t)(before * frame)));
}

// A plain FLAC of 16-bit stereo is handed on as it came, every byte (the first seconds were
// looked at), and jumps as before.
// What was given is let go of: a disc in one file is not kept whole in memory as it plays.
TEST(Carried, WhatWasHeardIsNotKept) {
	const Bytes one = dolby_test::dts_cd(cd_frames(10.0, 41));
	Bytes pcm;
	for (int i = 0; i < 18; ++i) pcm.insert(pcm.end(), one.begin(), one.end());                // three minutes: 190 MB decoded
	const std::unique_ptr<Source> src = open_source({test_files::write_file("dts-cd-long.wav", test_files::wav(2, 44100, 16, pcm))});
	ASSERT_EQ(src->format().channels, 6u);
	const auto resident = [] {
		std::ifstream in("/proc/self/statm");
		size_t all = 0, here = 0;
		in >> all >> here;
		return here * 4096;
	};
	std::vector<uint8_t> piece(52920);
	for (int i = 0; i < 20; ++i) src->read(piece.data(), piece.size());
	const size_t before = resident();
	uint64_t got = 0;
	while (const size_t n = src->read(piece.data(), piece.size())) got += n;
	EXPECT_GT(got, 150u << 20);
#if !defined(__SANITIZE_ADDRESS__)                                                              // (which keeps what was given back)
	if (before > 0) EXPECT_LT(resident(), before + (48u << 20));
#endif
}

TEST(Carried, MusicIsLeftAsItIs) {
	std::mt19937 rng(12);
	Bytes pcm(44100 * 4 * 3);
	for (size_t i = 0; i < pcm.size(); i += 2) {
		const int16_t v = (int16_t)(12000 * std::sin(i * 0.001) + (int)(rng() % 2000) - 1000);
		pcm[i] = (uint8_t)v;
		pcm[i + 1] = (uint8_t)((uint16_t)v >> 8);
	}
	const std::string flac = test_files::write_file("music.flac", test_files::flac_verbatim(2, 44100, pcm));
	const std::unique_ptr<Source> src = open_source({flac});
	EXPECT_EQ(src->codec(), "FLAC");
	EXPECT_EQ(src->format().pcm, PcmFormat::S16);
	EXPECT_EQ(src->coded_stream().coding, Coding::None);
	EXPECT_EQ(everything(*src), pcm);
	ASSERT_TRUE(src->seek(1.5));
	const Bytes rest = everything(*src);
	EXPECT_EQ(rest, Bytes(pcm.begin() + 44100 * 4 * 3 / 2, pcm.end()));
}

// A receiver that takes DTS is given the stream of a DTS CD, from a FLAC and from a WAV (which
// FFmpeg reads as DTS in 14-bit words); and the Dolby Digital of a capture in its bursts again.
TEST(Carried, AReceiverIsGivenTheStream) {
	const std::vector<Bytes> cd = cd_frames(2.0, 13);
	const Bytes expected = bursts_of(Coding::Dts, cd);
	for (const char* name : {"dts-cd-2.flac", "dts-cd-2.wav"}) {
		const Bytes body = dolby_test::dts_cd(cd);
		const std::string path = test_files::write_file(name, std::string(name).ends_with(".flac") ? test_files::flac_verbatim(2, 44100, body) : test_files::wav(2, 44100, 16, body));
		const std::unique_ptr<Source> decoded = open_source({path});
		ASSERT_EQ(decoded->coded_stream().coding, Coding::Dts) << name;
		EXPECT_EQ(decoded->format().channels, 6u) << name;
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		EXPECT_EQ(stream->format().kind, SampleKind::Coded);
		EXPECT_EQ(stream->format().coding, Coding::Dts);
		EXPECT_EQ(stream->format().rate, 44100u);
		EXPECT_EQ(stream->format().channels, 2u);
		EXPECT_EQ(everything(*stream), expected) << name;
		EXPECT_EQ(stream->damaged_frames(), 0u) << name;
	}
	const std::vector<Bytes> ac3 = dolby_test::frames(false, 1.5, 14);
	const Bytes capture = bursts_of(Coding::Ac3, ac3);
	for (const char* name : {"capture.flac", "capture.wav"}) {
		const std::string path = test_files::write_file(name, std::string(name).ends_with(".flac") ? test_files::flac_verbatim(2, 48000, capture) : test_files::wav(2, 48000, 16, capture));
		const std::unique_ptr<Source> decoded = open_source({path});
		EXPECT_EQ(decoded->format().channels, 6u) << name;
		EXPECT_EQ(decoded->coded_stream().coding, Coding::Ac3) << name;
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		EXPECT_EQ(stream->format().coding, Coding::Ac3);
		EXPECT_EQ(everything(*stream), capture) << name;           // the capture's own bursts
		if (std::string(name).ends_with(".flac")) {
			EXPECT_EQ(decoded->codec(), "Dolby Digital in FLAC");
			// What is not carried is not a stream.
			EXPECT_THROW(open_bitstream({path}, *decoded, Coding::Dts), SourceError);
		}
	}
}

// The tracks of a cue sheet in such a file (a DTS CD ripped as one image, FLAC or WAV), one after
// the other, are the whole file: decoded, without a seam (each begins with a jump into the file),
// and handed to a receiver, every frame once (a frame on the line between two tracks goes with
// the track it begins in). The cuts lie where a disc's do, on its sectors, not on frames.
TEST(Carried, TheTracksOfASheetMeetWithoutASeam) {
	const std::vector<Bytes> cd = cd_frames(3.0, 16);
	const Bytes body = dolby_test::dts_cd(cd);
	const Bytes bursts = bursts_of(Coding::Dts, cd);
	for (const char* name : {"dts-cd-album.flac", "dts-cd-album.wav"}) {
		const bool wav = std::string(name).ends_with(".wav");
		const std::string path = test_files::write_file(name, wav ? test_files::wav(2, 44100, 16, body) : test_files::flac_verbatim(2, 44100, body));
		const std::unique_ptr<Source> whole = open_source({path});
		EXPECT_EQ(whole->codec(), wav ? "DTS in WAV" : "DTS in FLAC");
		const Bytes expected = everything(*whole);
		Bytes joined, streams;
		const double cuts[] = {0, 44 * 588 / 44100.0, 143 * 588 / 44100.0, 0};
		for (int i = 0; i < 3; ++i) {
			TrackRef part{path, i};
			part.from = cuts[i];
			part.to = cuts[i + 1];
			const std::unique_ptr<Source> src = open_source(part);
			EXPECT_EQ(src->format().channels, 6u);
			const Bytes piece = everything(*src);
			joined.insert(joined.end(), piece.begin(), piece.end());
			const std::unique_ptr<Source> stream = open_bitstream(part, *src);
			EXPECT_EQ(stream->format().coding, Coding::Dts);
			const Bytes some = everything(*stream);
			streams.insert(streams.end(), some.begin(), some.end());
			EXPECT_EQ(stream->damaged_frames(), 0u) << name << " " << i;
		}
		EXPECT_EQ(joined.size(), expected.size()) << name;
		EXPECT_TRUE(joined == expected) << name;
		EXPECT_EQ(streams.size(), bursts.size()) << name;
		EXPECT_TRUE(streams == bursts) << name;
	}
	// A track of a file of DTS itself (a .dts with a cue sheet beside it) goes the same way.
	const std::string dts = test_files::write_file("dts-album.dts", dolby_test::joined(cd));
	const std::unique_ptr<Source> whole = open_source({dts});
	Bytes streams;
	const double cuts[] = {0, 44 * 588 / 44100.0, 143 * 588 / 44100.0, 0};
	for (int i = 0; i < 3; ++i) {
		TrackRef part{dts, i};
		part.from = cuts[i];
		part.to = cuts[i + 1];
		const std::unique_ptr<Source> src = open_source(part);
		const std::unique_ptr<Source> stream = open_bitstream(part, *src);
		const Bytes some = everything(*stream);
		streams.insert(streams.end(), some.begin(), some.end());
	}
	EXPECT_TRUE(streams == bursts);
	// A jump inside a track: on from the frame that holds the place, to the track's end.
	TrackRef second{dts, 1};
	second.from = cuts[1];
	second.to = cuts[2];
	const std::unique_ptr<Source> src = open_source(second);
	const std::unique_ptr<Source> stream = open_bitstream(second, *src);
	ASSERT_TRUE(stream->seek(0.5));
	const size_t first = (size_t)std::floor((cuts[1] + 0.5) * 44100 / 512);
	const size_t last = (size_t)std::ceil(cuts[2] * 44100 / 512);
	EXPECT_EQ(everything(*stream).size(), (last - first) * 512 * 4);
}

// Damage of every kind: the reader goes on with the next whole frame, counts what it passed
// over, and never reads beyond what it was given (run under the sanitizers).
TEST(Carried, DamageIsPassedOver) {
	std::mt19937 rng(17);
	const std::vector<Bytes> cd = cd_frames(1.0, 18);
	Bytes body = dolby_test::dts_cd(cd);
	// Garbage over the beginning of the tenth frame (1024 words each; garbage inside a frame is
	// the decoder's to notice), and elsewhere sync words with nonsense behind them.
	for (size_t i = 0; i < 600; ++i) body[2048 * 9 + i] = (uint8_t)rng();
	const auto strew = [&](Bytes& b, int count) {
		for (int k = 0; k < count; ++k) {
			const size_t at = (rng() % (b.size() / 2 - 8)) * 2;
			const uint16_t sync[4][2] = {{0x7FFE, 0x8001}, {0x1FFF, 0xE800}, {0xF872, 0x4E1F}, {0x0000, 0xFFFF}};
			const auto& w = sync[rng() % 4];
			b[at] = (uint8_t)w[0];
			b[at + 1] = (uint8_t)(w[0] >> 8);
			b[at + 2] = (uint8_t)w[1];
			b[at + 3] = (uint8_t)(w[1] >> 8);
		}
	};
	Bytes noise(200000);
	for (uint8_t& b : noise) b = (uint8_t)rng();
	strew(noise, 2000);
	for (const Carriage how : {Carriage::Dts14, Carriage::Dts16, Carriage::Bursts})
		for (const Bytes* what : {&body, &noise}) {
			Uncarrier u({how, false, how == Carriage::Bursts ? Coding::Ac3 : Coding::Dts, 44100});
			const std::vector<int16_t> s = samples(*what);
			Bytes out;
			for (size_t at = 0; at < s.size();) {
				const size_t n = std::min<size_t>(1 + rng() % 5000, s.size() - at);
				u.put(s.data() + at, n, out);
				at += n;
			}
		}
	Uncarrier u({Carriage::Dts14, false, Coding::Dts, 44100});
	const std::vector<int16_t> s = samples(body);
	Bytes out;
	u.put(s.data(), s.size(), out);
	EXPECT_EQ(u.passed_over(), 1u);
	EXPECT_EQ(out.size(), (cd.size() - 1) * 1792);
	// A file that carries DTS for two seconds and then turns into noise plays to its end.
	const std::vector<Bytes> more = cd_frames(2.0, 19);
	Bytes file = dolby_test::dts_cd(more);
	file.insert(file.end(), noise.begin(), noise.end());
	const std::unique_ptr<Source> src = open_source({test_files::write_file("dts-cd-then-noise.flac", test_files::flac_verbatim(2, 44100, file))});
	EXPECT_EQ(src->format().channels, 6u);
	const Bytes heard = everything(*src);
	EXPECT_EQ(heard.size(), more.size() * 512 * 6 * 4);
	EXPECT_GT(src->damaged_frames(), 0u);
}

// On files of one's own (set ARIETTA_TEST_CARRIED_FILES to paths, colon-separated, of cue sheets
// or audio files that carry such a stream; they are only read). The tracks of a sheet, decoded
// and handed over, must be the whole file to the byte; what was passed over is printed.
TEST(Carried, OnFilesOfOnesOwn) {
	const char* list = std::getenv("ARIETTA_TEST_CARRIED_FILES");
	if (!list || !*list) GTEST_SKIP() << "set ARIETTA_TEST_CARRIED_FILES to try it on files of your own";
	const auto digest = [](uint64_t h, const Bytes& b) {
		for (uint8_t c : b) h = (h ^ c) * 1099511628211ull;
		return h;
	};
	const auto through = [&](Source& src, uint64_t& h) {
		uint64_t n = 0;
		uint8_t piece[1 << 16];
		for (size_t got; (got = src.read(piece, sizeof piece)) > 0; n += got) h = digest(h, Bytes(piece, piece + got));
		return n;
	};
	std::string all = list;
	for (size_t at = 0; at <= all.size();) {
		const size_t end = std::min(all.find(':', at), all.size());
		const std::string given = all.substr(at, end - at);
		at = end + 1;
		if (given.empty()) continue;
		const std::vector<TrackRef> tracks = expand_path(given);
		ASSERT_FALSE(tracks.empty()) << given;
		const std::unique_ptr<Source> whole = open_source({tracks[0].path});
		std::printf("%s: %s, %s\n", given.c_str(), whole->codec().c_str(), whole->format().describe().c_str());
		ASSERT_TRUE(whole->coded_stream().carried) << "nothing found in " << given;
		uint64_t whole_pcm = 1469598103934665603ull, whole_bursts = whole_pcm;
		const uint64_t pcm_bytes = through(*whole, whole_pcm);
		const std::unique_ptr<Source> stream = open_bitstream({tracks[0].path}, *whole);
		const uint64_t burst_bytes = through(*stream, whole_bursts);
		std::printf("  whole: %.1f s decoded of %.1f s, %llu damaged; %.1f s of bursts, %llu passed over\n", pcm_bytes / ((double)whole->format().frame_bytes() * whole->format().rate), whole->duration(),
		            (unsigned long long)whole->damaged_frames(), burst_bytes / ((double)stream->format().frame_bytes() * stream->format().rate), (unsigned long long)stream->damaged_frames());
		if (tracks.size() < 2 || (tracks[0].from <= 0 && tracks[0].to <= 0)) continue;
		uint64_t parts_pcm = 1469598103934665603ull, parts_bursts = parts_pcm, pcm_sum = 0, burst_sum = 0;
		double slowest = 0;
		for (const TrackRef& t : tracks) {
			const auto t0 = std::chrono::steady_clock::now();
			const std::unique_ptr<Source> part = open_source(t);
			slowest = std::max(slowest, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
			pcm_sum += through(*part, parts_pcm);
			const std::unique_ptr<Source> s = open_bitstream(t, *part);
			burst_sum += through(*s, parts_bursts);
		}
		std::printf("  %zu tracks: decoded %s, bursts %s; slowest track to open %.3f s\n", tracks.size(), parts_pcm == whole_pcm ? "the same" : "DIFFERENT",
		            parts_bursts == whole_bursts ? "the same" : "DIFFERENT", slowest);
		EXPECT_EQ(pcm_sum, pcm_bytes);
		EXPECT_EQ(parts_pcm, whole_pcm);
		EXPECT_EQ(burst_sum, burst_bytes);
		EXPECT_EQ(parts_bursts, whole_bursts);
	}
}
