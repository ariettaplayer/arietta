// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Files with tags, written byte by byte for the tests of the library: the tags are in the layouts
// taggers really write, not made with the library that reads them.
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "test_files.h"

namespace test_files {

using Fields = std::vector<std::pair<std::string, std::string>>;

// --- FLAC ---------------------------------------------------------------------------------------

// The comment block of FLAC and Ogg files: a vendor name and "KEY=value" entries, lengths little-endian.
inline Bytes vorbis_comments(const Fields& fields) {
	Bytes b;
	const std::string vendor = "arietta tests";
	put_le(b, vendor.size(), 4);
	put_text(b, vendor.c_str());
	put_le(b, fields.size(), 4);
	for (const auto& [key, value] : fields) {
		const std::string entry = key + "=" + value;
		put_le(b, entry.size(), 4);
		b.insert(b.end(), entry.begin(), entry.end());
	}
	return b;
}

// A FLAC picture block. kind: 3 is the front cover, 4 the back.
inline Bytes flac_picture(unsigned kind, const std::string& mime, const std::string& description, const Bytes& image) {
	Bytes b;
	put_be(b, kind, 4);
	put_be(b, mime.size(), 4);
	put_text(b, mime.c_str());
	put_be(b, description.size(), 4);
	put_text(b, description.c_str());
	put_be(b, 1, 4);                           // width, height, depth, colours: not what is tested
	put_be(b, 1, 4);
	put_be(b, 24, 4);
	put_be(b, 0, 4);
	put_be(b, image.size(), 4);
	b.insert(b.end(), image.begin(), image.end());
	return b;
}

// A short FLAC file with metadata blocks (type, content) behind its stream information. `sound`: which recording it is.
inline Bytes flac_with(const std::vector<std::pair<unsigned, Bytes>>& blocks, unsigned frames = 2000, unsigned sound = 0) {
	Bytes samples(frames * 4);
	std::minstd_rand noise(sound);
	for (size_t i = 0; i < samples.size(); ++i) samples[i] = (uint8_t)(sound == 0 ? i * 7 : noise() >> 8);
	Bytes f = flac_verbatim(2, 44100, samples);
	if (blocks.empty()) return f;
	f[4] = 0x00;                               // the stream information is no longer the last block
	Bytes extra;
	for (size_t i = 0; i < blocks.size(); ++i) {
		extra.push_back((uint8_t)(blocks[i].first | (i + 1 == blocks.size() ? 0x80 : 0)));
		put_be(extra, blocks[i].second.size(), 3);
		extra.insert(extra.end(), blocks[i].second.begin(), blocks[i].second.end());
	}
	f.insert(f.begin() + 42, extra.begin(), extra.end());
	return f;
}
inline Bytes flac_tagged(const Fields& fields, unsigned sound = 0, unsigned frames = 2000) { return flac_with({{4, vorbis_comments(fields)}}, frames, sound); }
// A sound of its own for each name.
inline unsigned sound_of(const std::string& name) {
	unsigned sound = 2166136261u;
	for (const char c : name) sound = (sound ^ (uint8_t)c) * 16777619u;
	return sound | 1;
}

// --- ID3v2 --------------------------------------------------------------------------------------

inline void put_synchsafe(Bytes& out, uint32_t v) {
	for (int shift = 21; shift >= 0; shift -= 7) out.push_back((uint8_t)((v >> shift) & 0x7F));
}

inline Bytes id3_frame(const char* id, const Bytes& content, unsigned version = 4) {
	Bytes f;
	put_text(f, id);
	if (version == 4) put_synchsafe(f, (uint32_t)content.size());
	else put_be(f, content.size(), 4);
	put_be(f, 0, 2);
	f.insert(f.end(), content.begin(), content.end());
	return f;
}

// A text frame in UTF-8; several values are divided by a zero byte (version 2.4).
inline Bytes id3_text(const char* id, const std::vector<std::string>& values) {
	Bytes c = {3};
	for (size_t i = 0; i < values.size(); ++i) {
		if (i) c.push_back(0);
		c.insert(c.end(), values[i].begin(), values[i].end());
	}
	return id3_frame(id, c);
}

// A text frame of the tagger's own ("TXXX"): a name, then the values.
inline Bytes id3_user_text(const std::string& name, const std::vector<std::string>& values) {
	Bytes c = {3};
	c.insert(c.end(), name.begin(), name.end());
	for (const std::string& v : values) {
		c.push_back(0);
		c.insert(c.end(), v.begin(), v.end());
	}
	return id3_frame("TXXX", c);
}

// A picture ("APIC"): kind 3 is the front cover.
inline Bytes id3_picture(unsigned kind, const std::string& mime, const std::string& description, const Bytes& image) {
	Bytes c = {3};
	c.insert(c.end(), mime.begin(), mime.end());
	c.push_back(0);
	c.push_back((uint8_t)kind);
	c.insert(c.end(), description.begin(), description.end());
	c.push_back(0);
	c.insert(c.end(), image.begin(), image.end());
	return id3_frame("APIC", c);
}

inline Bytes id3_tag(const std::vector<Bytes>& frames, unsigned version = 4) {
	Bytes body;
	for (const Bytes& f : frames) body.insert(body.end(), f.begin(), f.end());
	Bytes t;
	put_text(t, "ID3");
	t.push_back((uint8_t)version);
	t.push_back(0);
	t.push_back(0);
	put_synchsafe(t, (uint32_t)body.size());
	t.insert(t.end(), body.begin(), body.end());
	return t;
}

// --- Files that carry an ID3v2 tag --------------------------------------------------------------

// MP3: frames that decode to silence (MPEG-1 layer III, 128 kbit/s, 44.1 kHz, 417 bytes each).
inline Bytes mp3_tagged(const Bytes& tag, unsigned frames = 40) {
	Bytes f = tag;
	for (unsigned i = 0; i < frames; ++i) {
		const uint8_t header[4] = {0xFF, 0xFB, 0x90, 0x00};
		f.insert(f.end(), header, header + 4);
		f.insert(f.end(), 413, 0);
	}
	return f;
}

// The rest of the family the same reader takes. MPEG-1 layer II at 160 kbit/s and 44.1 kHz
// (frames of 522 bytes), and AAC as a bare stream (".aac": each frame with a header of seven
// bytes that says low-complexity AAC, 44.1 kHz, two channels, 200 bytes).
inline Bytes mp2_frames(unsigned frames = 40) {
	Bytes f;
	for (unsigned i = 0; i < frames; ++i) {
		const uint8_t header[4] = {0xFF, 0xFD, 0x90, 0x00};
		f.insert(f.end(), header, header + 4);
		f.insert(f.end(), 518, 0);
	}
	return f;
}
inline Bytes aac_stream(unsigned frames = 60) {
	Bytes f;
	for (unsigned i = 0; i < frames; ++i) {
		const uint8_t header[7] = {0xFF, 0xF1, 0x50, 0x80, 0x19, 0x1F, 0xFC};
		f.insert(f.end(), header, header + 7);
		f.insert(f.end(), 193, 0);
	}
	return f;
}

// DSF: two channels of DSD64 in blocks of 4096 bytes, the tag at the end where the header points.
inline Bytes dsf_tagged(const Bytes& tag, unsigned blocks_per_channel = 2) {
	const uint32_t block = 4096, channels = 2;
	const uint64_t data = (uint64_t)block * channels * blocks_per_channel;
	const uint64_t tag_at = 28 + 52 + 12 + data;
	Bytes f;
	put_text(f, "DSD ");
	put_le(f, 28, 8);
	put_le(f, tag_at + tag.size(), 8);
	put_le(f, tag.empty() ? 0 : tag_at, 8);
	put_text(f, "fmt ");
	put_le(f, 52, 8);
	put_le(f, 1, 4);                           // version
	put_le(f, 0, 4);                           // DSD raw
	put_le(f, 2, 4);                           // channel type: stereo
	put_le(f, channels, 4);
	put_le(f, 2822400, 4);
	put_le(f, 1, 4);                           // bits per sample: 1 = the first sample is the lowest bit
	put_le(f, (uint64_t)block * blocks_per_channel * 8, 8);
	put_le(f, block, 4);
	put_le(f, 0, 4);
	put_text(f, "data");
	put_le(f, 12 + data, 8);
	f.insert(f.end(), (size_t)data, 0x69);
	f.insert(f.end(), tag.begin(), tag.end());
	return f;
}

// DSDIFF with the two places it has for text: its own chunks for artist and title ("DIIN"), and
// an ID3v2 tag in a chunk that taggers add.
inline Bytes dsdiff_tagged(const std::string& diin_artist, const std::string& diin_title, const Bytes& tag) {
	Bytes body;
	put_text(body, "DSD ");
	Bytes ver;
	put_be(ver, 0x01050000, 4);
	put_chunk(body, "FVER", ver);
	put_chunk(body, "PROP", dsdiff_properties(2, 2822400, false));
	put_chunk(body, "DSD ", Bytes(2 * 35280, 0x69));
	if (!diin_artist.empty() || !diin_title.empty()) {
		Bytes diin;
		const auto text_chunk = [&](const char* id, const std::string& s) {
			Bytes c;
			put_be(c, s.size(), 4);
			c.insert(c.end(), s.begin(), s.end());
			put_chunk(diin, id, c);
		};
		if (!diin_artist.empty()) text_chunk("DIAR", diin_artist);
		if (!diin_title.empty()) text_chunk("DITI", diin_title);
		put_chunk(body, "DIIN", diin);
	}
	if (!tag.empty()) put_chunk(body, "ID3 ", tag);
	return dsdiff_wrap(body);
}

// WAV with a list of "INFO" texts, as recording programs write them.
inline Bytes wav_with_info(const Fields& info, const Bytes& samples = Bytes(4 * 1000, 0)) {
	Bytes f = wav(2, 44100, 16, samples);
	Bytes list;
	put_text(list, "INFO");
	for (const auto& [id, value] : info) {
		put_text(list, id.c_str());
		put_le(list, value.size() + 1, 4);
		list.insert(list.end(), value.begin(), value.end());
		list.push_back(0);
		if ((value.size() + 1) & 1) list.push_back(0);
	}
	put_text(f, "LIST");
	put_le(f, list.size(), 4);
	f.insert(f.end(), list.begin(), list.end());
	const uint32_t riff = (uint32_t)f.size() - 8;
	for (int i = 0; i < 4; ++i) f[4 + i] = (uint8_t)(riff >> (8 * i));
	return f;
}

}  // namespace test_files
