// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Helpers that write small test files (DSDIFF, WAV) from data the tests generate.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>

#include "engine/source.h"

namespace test_files {

using Bytes = std::vector<uint8_t>;

// A fresh directory for one test binary run; removed when the process ends normally.
inline const std::filesystem::path& temp_dir() {
	struct Dir {
		std::filesystem::path path;
		Dir() {
			path = std::filesystem::temp_directory_path() / ("arietta-tests-" + std::to_string(getpid()));
			std::filesystem::create_directories(path);
		}
		~Dir() {
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};
	static Dir dir;
	return dir.path;
}

inline std::string write_file(const std::string& name, const Bytes& data) {
	const std::string path = (temp_dir() / name).generic_string();
	std::FILE* f = std::fopen(path.c_str(), "wb");
	if (f) {
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
	}
	return path;
}

// What begins as a JPEG and goes on as noise, of so many bytes: a cover for a file's tags.
inline Bytes jpeg_of(size_t size) {
	Bytes b(size);
	uint32_t noise = 1;
	for (uint8_t& v : b) v = (uint8_t)((noise = noise * 1664525u + 1013904223u) >> 24);
	const uint8_t head[] = {0xFF, 0xD8, 0xFF, 0xE0};
	std::copy_n(head, std::min(size, sizeof head), b.begin());
	return b;
}

inline void put_be(Bytes& out, uint64_t v, int bytes) {
	for (int i = bytes - 1; i >= 0; --i) out.push_back((uint8_t)(v >> (8 * i)));
}
inline void put_le(Bytes& out, uint64_t v, int bytes) {
	for (int i = 0; i < bytes; ++i) out.push_back((uint8_t)(v >> (8 * i)));
}
inline void put_text(Bytes& out, const char* s) {
	// In one piece: byte by byte, GCC 16 at -O3 takes the growing vector for a write past its end
	// (-Wstringop-overflow inside libstdc++, in a Release build of the tests).
	out.insert(out.end(), (const uint8_t*)s, (const uint8_t*)s + std::strlen(s));
}

// A DSDIFF chunk: id, 64-bit big-endian size, data, padded to an even length.
inline void put_chunk(Bytes& out, const char* id, const Bytes& data) {
	put_text(out, id);
	put_be(out, data.size(), 8);
	out.insert(out.end(), data.begin(), data.end());
	if (data.size() & 1) out.push_back(0);
}

inline Bytes dsdiff_properties(unsigned channels, uint32_t rate, bool dst) {
	Bytes prop;
	put_text(prop, "SND ");
	Bytes fs;
	put_be(fs, rate, 4);
	put_chunk(prop, "FS  ", fs);
	Bytes chnl;
	put_be(chnl, channels, 2);
	for (unsigned c = 0; c < channels; ++c) put_text(chnl, channels == 2 ? (c ? "SRGT" : "SLFT") : "C000");
	put_chunk(prop, "CHNL", chnl);
	Bytes cmpr;
	put_text(cmpr, dst ? "DST " : "DSD ");
	const char* name = dst ? "DST Encoded" : "not compressed";
	cmpr.push_back((uint8_t)std::char_traits<char>::length(name));
	put_text(cmpr, name);
	put_chunk(prop, "CMPR", cmpr);
	return prop;
}

inline Bytes dsdiff_wrap(const Bytes& body) {
	Bytes file;
	put_text(file, "FRM8");
	put_be(file, body.size(), 8);
	file.insert(file.end(), body.begin(), body.end());
	return file;
}

// Plain (uncompressed) DSDIFF. dsd: byte-interleaved channels.
inline Bytes dsdiff_plain(unsigned channels, const Bytes& dsd, uint32_t rate = 2822400) {
	Bytes body;
	put_text(body, "DSD ");
	Bytes ver;
	put_be(ver, 0x01050000, 4);
	put_chunk(body, "FVER", ver);
	put_chunk(body, "PROP", dsdiff_properties(channels, rate, false));
	put_chunk(body, "DSD ", dsd);
	return dsdiff_wrap(body);
}

// DSF of DSD as Arietta holds it (channels byte by byte, the first sample in the highest bit):
// blocks of 4096 bytes a channel, the first sample in the lowest bit, the last block filled up.
inline Bytes dsf(unsigned channels, const Bytes& dsd, uint32_t rate = 2822400) {
	const uint32_t block = 4096;
	const uint64_t per_channel = dsd.size() / channels;
	const uint64_t blocks = (per_channel + block - 1) / block;
	const uint64_t data = blocks * block * channels;
	Bytes f;
	put_text(f, "DSD ");
	put_le(f, 28, 8);
	put_le(f, 28 + 52 + 12 + data, 8);
	put_le(f, 0, 8);                           // no tag
	put_text(f, "fmt ");
	put_le(f, 52, 8);
	put_le(f, 1, 4);                           // version
	put_le(f, 0, 4);                           // DSD raw
	put_le(f, channels == 1 ? 1 : 2, 4);       // channel type: mono or stereo
	put_le(f, channels, 4);
	put_le(f, rate, 4);
	put_le(f, 1, 4);                           // bits per sample: 1 = the first sample is the lowest bit
	put_le(f, per_channel * 8, 8);
	put_le(f, block, 4);
	put_le(f, 0, 4);
	put_text(f, "data");
	put_le(f, 12 + data, 8);
	const auto reversed = [](uint8_t b) {
		b = (uint8_t)((b & 0xF0) >> 4 | (b & 0x0F) << 4);
		b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
		return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
	};
	for (uint64_t k = 0; k < blocks; ++k)
		for (unsigned c = 0; c < channels; ++c)
			for (uint64_t i = k * block; i < (k + 1) * block; ++i) f.push_back(i < per_channel ? reversed(dsd[i * channels + c]) : 0);
	return f;
}

// DST-compressed DSDIFF from ready-made DST frames (75 per second), optionally with the frame index.
// crcs: a checksum chunk ('DSTC') behind each frame, with these values.
inline Bytes dsdiff_dst(unsigned channels, const std::vector<Bytes>& frames, bool with_index, uint32_t rate = 2822400,
                        const std::vector<uint32_t>* crcs = nullptr) {
	Bytes body;
	put_text(body, "DSD ");
	Bytes ver;
	put_be(ver, 0x01050000, 4);
	put_chunk(body, "FVER", ver);
	put_chunk(body, "PROP", dsdiff_properties(channels, rate, true));

	Bytes dst;
	Bytes frte;
	put_be(frte, frames.size(), 4);
	put_be(frte, 75, 2);
	put_chunk(dst, "FRTE", frte);
	// Where the DST chunk's data will start in the file: FRM8 header (12) + body so far + DST header (12).
	const uint64_t dst_data_at = 12 + body.size() + 12;
	Bytes index;
	for (size_t i = 0; i < frames.size(); ++i) {
		const Bytes& f = frames[i];
		put_be(index, dst_data_at + dst.size() + 12, 8);   // points at the frame data, behind its header
		put_be(index, f.size(), 4);
		put_chunk(dst, "DSTF", f);
		if (crcs) {
			Bytes crc;
			put_be(crc, (*crcs)[i], 4);
			put_chunk(dst, "DSTC", crc);
		}
	}
	put_chunk(body, "DST ", dst);
	if (with_index) put_chunk(body, "DSTI", index);
	return dsdiff_wrap(body);
}

// PCM WAV, little-endian, `bits` = 16 or 24. samples: interleaved, already as the bytes of the file.
// A tracker's module in the oldest form (ProTracker, four channels, "M.K."), written byte by byte:
// one instrument (a square wave of 32 samples, looped), one pattern of 16 rows at speed 6 and 125
// beats a minute (16 x 6 ticks of 20 ms: 1.92 s), a note on the first row and an octave up on
// the second channel at row 8. Its name is `title` (at most 20 letters).
inline Bytes tracker_module(const std::string& title = "Made Up Module") {
	Bytes out;
	const auto put16 = [&](unsigned v) {
		out.push_back((uint8_t)(v >> 8));
		out.push_back((uint8_t)v);
	};
	for (size_t i = 0; i < 20; ++i) out.push_back(i < title.size() ? (uint8_t)title[i] : 0);
	for (int i = 0; i < 31; ++i) {
		const std::string name = i == 0 ? "square" : "";
		for (size_t k = 0; k < 22; ++k) out.push_back(k < name.size() ? (uint8_t)name[k] : 0);
		put16(i == 0 ? 16 : 0);              // length in words
		out.push_back(0);                    // finetune
		out.push_back(i == 0 ? 64 : 0);      // volume
		put16(0);                            // loop start
		put16(i == 0 ? 16 : 1);              // loop length in words
	}
	out.push_back(1);                        // the song is one pattern long
	out.push_back(127);
	for (int i = 0; i < 128; ++i) out.push_back(0);
	for (char c : std::string("M.K.")) out.push_back((uint8_t)c);
	Bytes pattern(64 * 4 * 4, 0);
	const auto cell = [&](int row, int channel, unsigned sample, unsigned period, unsigned effect, unsigned param) {
		uint8_t* c = &pattern[(size_t)(row * 4 + channel) * 4];
		c[0] = (uint8_t)((sample & 0xF0) | ((period >> 8) & 0x0F));
		c[1] = (uint8_t)period;
		c[2] = (uint8_t)(((sample & 0x0F) << 4) | (effect & 0x0F));
		c[3] = (uint8_t)param;
	};
	cell(0, 0, 1, 428, 0xF, 6);              // C, the instrument, speed 6
	cell(8, 1, 1, 214, 0, 0);                // an octave up
	cell(15, 0, 0, 0, 0xD, 0);               // on to the next pattern (there is none: the end)
	out.insert(out.end(), pattern.begin(), pattern.end());
	for (int i = 0; i < 32; ++i) out.push_back(i < 16 ? 0x40 : 0xC0);
	return out;
}

inline Bytes wav(unsigned channels, uint32_t rate, unsigned bits, const Bytes& samples) {
	Bytes f;
	put_text(f, "RIFF");
	put_le(f, 36 + samples.size(), 4);
	put_text(f, "WAVEfmt ");
	put_le(f, 16, 4);
	put_le(f, 1, 2);
	put_le(f, channels, 2);
	put_le(f, rate, 4);
	put_le(f, (uint64_t)rate * channels * bits / 8, 4);
	put_le(f, channels * bits / 8, 2);
	put_le(f, bits, 2);
	put_text(f, "data");
	put_le(f, samples.size(), 4);
	f.insert(f.end(), samples.begin(), samples.end());
	return f;
}

// WAV with 32-bit float samples (what measuring programs write filters as). samples: interleaved.
inline Bytes wav_float(unsigned channels, uint32_t rate, const std::vector<float>& samples) {
	Bytes f;
	put_text(f, "RIFF");
	put_le(f, 36 + samples.size() * 4, 4);
	put_text(f, "WAVEfmt ");
	put_le(f, 16, 4);
	put_le(f, 3, 2);                           // IEEE float
	put_le(f, channels, 2);
	put_le(f, rate, 4);
	put_le(f, (uint64_t)rate * channels * 4, 4);
	put_le(f, channels * 4, 2);
	put_le(f, 32, 2);
	put_text(f, "data");
	put_le(f, samples.size() * 4, 4);
	const size_t at = f.size();
	f.resize(at + samples.size() * 4);
	std::memcpy(f.data() + at, samples.data(), samples.size() * 4);
	return f;
}

// Wave64 (".w64"): the WAV layout with 16-byte names and 64-bit sizes, for files beyond 4 GiB.
// samples: interleaved, as the bytes of the file.
inline Bytes wave64(unsigned channels, uint32_t rate, unsigned bits, const Bytes& samples) {
	const auto name = [](Bytes& out, const char* four, bool riff) {
		put_text(out, four);
		static const uint8_t riff_rest[12] = {0x2E, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00};
		static const uint8_t rest[12] = {0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A};
		out.insert(out.end(), riff ? riff_rest : rest, (riff ? riff_rest : rest) + 12);
	};
	const size_t padded = (samples.size() + 7) / 8 * 8;
	Bytes f;
	name(f, "riff", true);
	put_le(f, 24 + 16 + 24 + 16 + 24 + padded, 8);          // the whole file
	name(f, "wave", false);
	name(f, "fmt ", false);
	put_le(f, 24 + 16, 8);
	put_le(f, 1, 2);
	put_le(f, channels, 2);
	put_le(f, rate, 4);
	put_le(f, (uint64_t)rate * channels * bits / 8, 4);
	put_le(f, channels * bits / 8, 2);
	put_le(f, bits, 2);
	name(f, "data", false);
	put_le(f, 24 + samples.size(), 8);
	f.insert(f.end(), samples.begin(), samples.end());
	f.resize(f.size() + padded - samples.size(), 0);
	return f;
}

// A FLAC file made by flac_verbatim() with one more metadata block behind its stream information
// (type 4: Vorbis comments, 6: a picture).
inline Bytes flac_with_block(Bytes flac, unsigned type, const Bytes& content) {
	flac[4] = 0x00;                            // the stream information is no longer the last block
	Bytes block = {(uint8_t)(type | 0x80), (uint8_t)(content.size() >> 16), (uint8_t)(content.size() >> 8), (uint8_t)content.size()};
	block.reserve(block.size() + content.size());
	block.insert(block.end(), content.begin(), content.end());
	flac.insert(flac.begin() + 42, block.begin(), block.end());
	return flac;
}

// FLAC's cue sheet block (type 5) of a CD: per track where it lies (in samples), its number,
// ISRC, kind and pre-emphasis, and its indices (relative to the track). The lead-out is a track
// of number 170 without indices.
struct FlacCueTrack {
	uint64_t offset = 0;
	int number = 0;
	std::string isrc;
	bool audio = true, preemphasis = false;
	std::vector<std::pair<uint64_t, int>> indices;   // (offset, number)
};
inline Bytes flac_cue_block(const std::vector<FlacCueTrack>& tracks) {
	Bytes b(128, 0);                           // no catalogue number
	put_be(b, 88200, 8);                       // the lead-in of a CD
	b.push_back(0x80);                         // a CD
	b.insert(b.end(), 258, 0);
	b.push_back((uint8_t)tracks.size());
	for (const FlacCueTrack& t : tracks) {
		put_be(b, t.offset, 8);
		b.push_back((uint8_t)t.number);
		std::string isrc = t.isrc;
		isrc.resize(12, '\0');
		b.insert(b.end(), isrc.begin(), isrc.end());
		b.push_back((uint8_t)((t.audio ? 0 : 0x80) | (t.preemphasis ? 0x40 : 0)));
		b.insert(b.end(), 13, 0);
		b.push_back((uint8_t)t.indices.size());
		for (const auto& [offset, number] : t.indices) {
			put_be(b, offset, 8);
			b.push_back((uint8_t)number);
			b.insert(b.end(), 3, 0);
		}
	}
	return b;
}

// A FLAC file, 16 bits, written without compression ("verbatim" subframes), in blocks of 4096
// samples: a real file of a format whose packets are long, for seeking into the middle of one.
// samples: interleaved 16-bit little-endian, as in a WAV file.
inline Bytes flac_verbatim(unsigned channels, uint32_t rate, const Bytes& samples) {
	const size_t frames = samples.size() / (2 * channels);
	const unsigned block = 4096;
	const auto crc8 = [](const uint8_t* p, size_t n) {
		uint8_t crc = 0;
		for (size_t i = 0; i < n; ++i) {
			crc ^= p[i];
			for (int b = 0; b < 8; ++b) crc = (uint8_t)((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
		}
		return crc;
	};
	const auto crc16 = [](const uint8_t* p, size_t n) {
		uint16_t crc = 0;
		for (size_t i = 0; i < n; ++i) {
			crc ^= (uint16_t)(p[i] << 8);
			for (int b = 0; b < 8; ++b) crc = (uint16_t)((crc & 0x8000) ? (crc << 1) ^ 0x8005 : crc << 1);
		}
		return crc;
	};
	Bytes f;
	put_text(f, "fLaC");
	f.push_back(0x80);                         // the last metadata block, of type STREAMINFO
	put_be(f, 34, 3);
	put_be(f, block, 2);
	put_be(f, block, 2);
	put_be(f, 0, 3);                           // smallest and largest frame: not given
	put_be(f, 0, 3);
	// 20 bits rate, 3 bits channels - 1, 5 bits bits per sample - 1, 36 bits number of samples
	const uint64_t packed = ((uint64_t)rate << 44) | ((uint64_t)(channels - 1) << 41) | ((uint64_t)15 << 36) | (uint64_t)frames;
	put_be(f, packed, 8);
	f.insert(f.end(), 16, 0);                  // no checksum of the audio
	for (size_t first = 0, number = 0; first < frames; first += block, ++number) {
		const unsigned n = (unsigned)std::min<size_t>(block, frames - first);
		Bytes frame = {0xFF, 0xF8};            // sync, blocks of a fixed size
		frame.push_back((uint8_t)((n == block ? 0xC : 0x7) << 4));          // block size 4096, or 16 bits follow; rate as in the header
		frame.push_back((uint8_t)(((channels - 1) << 4) | (4 << 1)));       // channels side by side, 16 bits
		if (number < 0x80) {                    // the frame number, written the way UTF-8 writes characters
			frame.push_back((uint8_t)number);
		} else if (number < 0x800) {
			frame.push_back((uint8_t)(0xC0 | (number >> 6)));
			frame.push_back((uint8_t)(0x80 | (number & 0x3F)));
		} else {
			frame.push_back((uint8_t)(0xE0 | (number >> 12)));
			frame.push_back((uint8_t)(0x80 | ((number >> 6) & 0x3F)));
			frame.push_back((uint8_t)(0x80 | (number & 0x3F)));
		}
		if (n != block) put_be(frame, n - 1, 2);
		frame.push_back(crc8(frame.data(), frame.size()));
		for (unsigned c = 0; c < channels; ++c) {
			frame.push_back(0x02);             // a verbatim subframe, no wasted bits
			for (unsigned i = 0; i < n; ++i) {
				const uint8_t* s = samples.data() + ((first + i) * channels + c) * 2;
				frame.push_back(s[1]);         // FLAC writes the high byte first
				frame.push_back(s[0]);
			}
		}
		put_be(frame, crc16(frame.data(), frame.size()), 2);
		f.insert(f.end(), frame.begin(), frame.end());
	}
	return f;
}

// Everything a source delivers from its current position.
inline Bytes read_all(arietta::Source& src, size_t chunk = 6000) {
	Bytes all, buf(chunk);
	for (;;) {
		const size_t n = src.read(buf.data(), buf.size());
		if (n == 0) break;
		all.insert(all.end(), buf.begin(), buf.begin() + (long)n);
	}
	return all;
}

}  // namespace test_files
