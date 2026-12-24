// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Writes a small SACD disc image for tests: Master TOC, one area TOC with track lists and track
// titles, and audio sectors holding the frames the test supplies. Only what the reader needs.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "scarletbook.h"
#include "endianess.h"
#include "test_files.h"

namespace sacd_test {

struct Track {
	unsigned first_frame;   // index into ImageSpec::frames
	unsigned frames;        // the track's own length; what follows up to the next track is the pause
	std::string title;
	std::string performer = {}, composer = {};   // further texts of the track, if any
	std::string isrc = {};                       // 12 characters
	uint8_t genre = 0;                           // index into the general table of genres; 0: none
};

struct ImageSpec {
	unsigned channels = 2;
	bool dst = false;                            // frames are DST frames, the area is declared DST
	std::vector<std::vector<uint8_t>> frames;    // every frame of the area in order, lead-in included
	std::vector<Track> tracks;
	uint64_t sectors_in_front = 0;               // 65536 gives an image like the "offset" rips
	unsigned other_packet = 0;                   // bytes of a packet of no known kind at the head of every sector
	// The disc's texts, as the bytes that go on the disc, in the character set it declares.
	uint8_t character_set = CHAR_SET_ISO646;
	std::string album_title = "Test Album", album_artist = "Test Artist", album_publisher = {};
	std::string disc_title = {}, disc_artist = {};
	std::string album_catalog = {}, disc_catalog = {};   // up to 16 characters, padded with spaces on the disc
	unsigned year = 2026, month = 0, day = 0;
	uint8_t genre = 0;
	unsigned set_size = 1, set_number = 1;
};

struct Image {
	std::string path;
	std::vector<uint32_t> first_sector, last_sector;   // per frame: where it starts and ends
	uint32_t first_audio_sector = 0, last_audio_sector = 0;
	uint64_t sectors_in_front = 0;
};

constexpr uint32_t kAreaTocSector = 540, kSecondAreaTocSector = 550, kAreaTocSectors = 6, kFirstAudioSector = 600;

inline void timecode(unsigned frame, uint8_t& m, uint8_t& s, uint8_t& f) {
	m = (uint8_t)(frame / (75 * 60));
	s = (uint8_t)(frame / 75 % 60);
	f = (uint8_t)(frame % 75);
}

// Writes an image with one area, or with two: `spec` first and `second` behind it (a disc with a
// stereo and a multichannel area). The disc's own texts are those of `spec`. `second_image`, if
// given, receives where the second area's frames lie.
inline Image write_image(const std::string& name, const ImageSpec& spec, const ImageSpec* second = nullptr, Image* second_image = nullptr) {
	using Sector = std::vector<uint8_t>;
	Image img;
	img.path = (test_files::temp_dir() / name).generic_string();
	std::FILE* f = std::fopen(img.path.c_str(), "wb");
	if (!f) throw std::runtime_error("cannot write " + img.path);
	const auto put = [&](uint32_t lsn, const void* data, size_t size) {
		if (size > SACD_LSN_SIZE) throw std::logic_error("TOC structure larger than a sector");
		Sector s(SACD_LSN_SIZE, 0);
		std::memcpy(s.data(), data, size);
		fseeko(f, (off_t)((spec.sectors_in_front + lsn) * SACD_LSN_SIZE), SEEK_SET);
		std::fwrite(s.data(), 1, s.size(), f);
	};

	uint32_t next_audio = kFirstAudioSector;
	const auto write_area = [&](const ImageSpec& spec, uint32_t toc_sector, Image& img) {
		const uint32_t first_audio = next_audio;
		const unsigned frame_info_size = spec.dst ? 4 : 3;
		struct Packet { bool start; unsigned frame; size_t offset, length; };
		struct Pending { std::vector<Packet> packets; unsigned starts = 0; size_t used = 1; };
		const size_t other = spec.other_packet ? 2 + spec.other_packet : 0;

		img.sectors_in_front = spec.sectors_in_front;
		img.first_sector.resize(spec.frames.size());
		img.last_sector.resize(spec.frames.size());
		std::vector<Sector> audio;

		Pending cur;
		const auto flush = [&] {
			Sector s(SACD_LSN_SIZE, 0);
			audio_frame_header_t h{};
			h.dst_encoded = spec.dst ? 1 : 0;
			h.frame_info_count = cur.starts;
			h.packet_info_count = (uint8_t)(cur.packets.size() + (other ? 1 : 0));
			std::memcpy(s.data(), &h, 1);
			size_t pos = 1;
			if (other) {
				s[pos++] = (uint8_t)(5 << 3);
				s[pos++] = (uint8_t)spec.other_packet;
			}
			for (const Packet& p : cur.packets) {
				s[pos++] = (uint8_t)((p.start ? 0x80 : 0) | (DATA_TYPE_AUDIO << 3) | (p.length >> 8));
				s[pos++] = (uint8_t)(p.length & 0xff);
			}
			for (const Packet& p : cur.packets) {
				if (!p.start) continue;
				timecode(p.frame, s[pos], s[pos + 1], s[pos + 2]);
				pos += frame_info_size;
			}
			for (unsigned k = 0; k < spec.other_packet; ++k) s[pos++] = 0xEE;
			for (const Packet& p : cur.packets) {
				std::memcpy(s.data() + pos, spec.frames[p.frame].data() + p.offset, p.length);
				pos += p.length;
			}
			audio.push_back(std::move(s));
			cur = Pending{};
		};
		for (unsigned i = 0; i < spec.frames.size(); ++i) {
			size_t done = 0;
			bool start = true;
			const size_t size = spec.frames[i].size();
			while (done < size) {
				const size_t overhead = 2 + (start ? frame_info_size : 0);
				if (cur.packets.size() + (other ? 1 : 0) == 7 || cur.used + other + overhead + 1 > SACD_LSN_SIZE) flush();
				const size_t n = std::min<size_t>({size - done, SACD_LSN_SIZE - cur.used - other - overhead, 2047});
				const uint32_t sector = first_audio + (uint32_t)audio.size();
				if (start) img.first_sector[i] = sector;
				img.last_sector[i] = sector;
				cur.packets.push_back({start, i, done, n});
				if (start) ++cur.starts;
				cur.used += overhead + n;
				done += n;
				start = false;
			}
		}
		if (!cur.packets.empty()) flush();
		img.first_audio_sector = first_audio;
		img.last_audio_sector = first_audio + (uint32_t)audio.size() - 1;


		// Area TOC, then the two track lists and the track text.
		const unsigned tracks = (unsigned)spec.tracks.size();
		area_toc_t a{};
		std::memcpy(a.id, spec.channels == 2 ? "TWOCHTOC" : "MULCHTOC", 8);
		a.version.major = 1;
		a.version.minor = 20;
		a.size = hton16(kAreaTocSectors);
		a.sample_frequency = 4;
		a.frame_format = spec.dst ? FRAME_FORMAT_DST : FRAME_FORMAT_DSD_3_IN_14;
		a.channel_count = (uint8_t)spec.channels;
		a.loudspeaker_config = spec.channels == 2 ? 0 : spec.channels == 5 ? 3 : 4;
		a.track_count = (uint8_t)tracks;
		a.track_start = hton32(img.first_audio_sector);
		a.track_end = hton32(img.last_audio_sector);
		a.text_area_count = 1;
		a.languages[0].character_set = spec.character_set;
		put(toc_sector, &a, sizeof a);

		area_tracklist_offset_t offsets{};
		std::memcpy(offsets.id, "SACDTRL1", 8);
		area_tracklist_time_t times{};
		std::memcpy(times.id, "SACDTRL2", 8);
		Sector text(SACD_LSN_SIZE, 0);
		std::memcpy(text.data(), "SACDTTxt", 8);
		size_t text_used = 600;                      // behind the table of positions (255 tracks at most)
		area_isrc_genre_t codes{};
		std::memcpy(codes.id, "SACD_IGL", 8);
		for (unsigned t = 0; t < tracks; ++t) {
			const Track& tr = spec.tracks[t];
			const uint32_t start = img.first_sector[tr.first_frame];
			const uint32_t end = img.last_sector[tr.first_frame + tr.frames - 1];
			offsets.track_start_lsn[t] = hton32(start);
			offsets.track_length_lsn[t] = hton32(end - start + 1);
			timecode(tr.first_frame, times.start[t].minutes, times.start[t].seconds, times.start[t].frames);
			timecode(tr.frames, times.duration[t].minutes, times.duration[t].seconds, times.duration[t].frames);
			// Track text: number of items, three unused bytes, then per item a type, 0x20 and a string
			// that ends with a zero; items start at multiples of four bytes.
			const size_t at = text_used;
			text[8 + 2 * t] = (uint8_t)(at >> 8);
			text[8 + 2 * t + 1] = (uint8_t)(at & 0xff);
			size_t pos = at + 4;
			const auto item = [&](uint8_t type, const std::string& s) {
				if (s.empty()) return;
				if (pos + 2 + s.size() + 4 > text.size()) throw std::logic_error("the tracks' texts do not fit in a sector");
				text[pos] = type;
				text[pos + 1] = 0x20;
				std::memcpy(text.data() + pos + 2, s.data(), s.size());
				pos = (pos + 2 + s.size() + 1 + 3) & ~(size_t)3;
				++text[at];
			};
			item(TRACK_TYPE_TITLE, tr.title);
			item(TRACK_TYPE_PERFORMER, tr.performer);
			item(TRACK_TYPE_COMPOSER, tr.composer);
			text_used = pos;
			if (tr.isrc.size() == 12) std::memcpy(&codes.isrc[t], tr.isrc.data(), 12);
			if (tr.genre) {
				codes.track_genre[t].category = 1;
				codes.track_genre[t].genre = tr.genre;
			}
		}
		put(toc_sector + 1, &offsets, sizeof offsets);
		put(toc_sector + 2, &times, sizeof times);
		put(toc_sector + 3, text.data(), text.size());
		// The list of recording codes and genres takes two sectors.
		for (unsigned part = 0; part < 2; ++part) {
			Sector s(SACD_LSN_SIZE, 0);
			const size_t from = (size_t)part * SACD_LSN_SIZE;
			if (from < sizeof codes) std::memcpy(s.data(), (const uint8_t*)&codes + from, std::min<size_t>(SACD_LSN_SIZE, sizeof codes - from));
			put(toc_sector + 4 + part, s.data(), s.size());
		}

		for (size_t i = 0; i < audio.size(); ++i) put(first_audio + (uint32_t)i, audio[i].data(), audio[i].size());
		next_audio = first_audio + (uint32_t)audio.size();
	};
	write_area(spec, kAreaTocSector, img);
	if (second) {
		Image other;
		other.path = img.path;
		write_area(*second, kSecondAreaTocSector, other);
		if (second_image) *second_image = other;
	}

	// Master TOC: sector 510, eight text sectors, one manufacturer sector.
	master_toc_t m{};
	std::memcpy(m.id, "SACDMTOC", 8);
	m.version.major = 1;
	m.version.minor = 20;
	m.album_set_size = hton16((uint16_t)spec.set_size);
	m.album_sequence_number = hton16((uint16_t)spec.set_number);
	const auto padded = [](char* field, const std::string& text) {
		if (text.empty()) return;
		std::memset(field, ' ', 16);
		std::memcpy(field, text.data(), std::min<size_t>(text.size(), 16));
	};
	padded(m.album_catalog_number, spec.album_catalog);
	padded(m.disc_catalog_number, spec.disc_catalog);
	if (spec.genre) {
		m.disc_genre[0].category = 1;
		m.disc_genre[0].genre = spec.genre;
	}
	m.disc_date_month = (uint8_t)spec.month;
	m.disc_date_day = (uint8_t)spec.day;
	m.area_1_toc_1_start = hton32(kAreaTocSector);
	m.area_1_toc_size = hton16(kAreaTocSectors);
	if (second) {
		m.area_2_toc_1_start = hton32(kSecondAreaTocSector);
		m.area_2_toc_size = hton16(kAreaTocSectors);
	}
	m.disc_date_year = hton16((uint16_t)spec.year);
	m.text_area_count = 1;
	m.locales[0].character_set = spec.character_set;
	put(START_OF_MASTER_TOC, &m, sizeof m);
	for (unsigned i = 0; i < MAX_LANGUAGE_COUNT; ++i) {
		master_sacd_text_t t{};
		std::memcpy(t.id, "SACDText", 8);
		if (i == 0) {
			size_t used = 0;
			const auto place = [&](uint16_t& position, const std::string& text) {
				if (text.empty()) return;
				if (used + text.size() + 1 > sizeof t.data) throw std::logic_error("the album's texts do not fit");
				position = hton16((uint16_t)(t.data - (uint8_t*)&t + used));
				std::memcpy(t.data + used, text.data(), text.size());
				used += (text.size() + 1 + 3) & ~(size_t)3;
			};
			place(t.album_title_position, spec.album_title);
			place(t.album_artist_position, spec.album_artist);
			place(t.album_publisher_position, spec.album_publisher);
			place(t.disc_title_position, spec.disc_title);
			place(t.disc_artist_position, spec.disc_artist);
		}
		put(START_OF_MASTER_TOC + 1 + i, &t, sizeof t);
	}
	master_man_t man{};
	std::memcpy(man.id, "SACD_Man", 8);
	put(START_OF_MASTER_TOC + 9, &man, sizeof man);

	std::fclose(f);
	return img;
}

// Overwrite one sector of an image file.
inline void smash_sector(const Image& img, uint32_t lsn, const std::vector<uint8_t>& s) {
	std::FILE* f = std::fopen(img.path.c_str(), "r+b");
	if (!f) throw std::runtime_error("cannot reopen " + img.path);
	fseeko(f, (off_t)((img.sectors_in_front + lsn) * SACD_LSN_SIZE), SEEK_SET);
	std::fwrite(s.data(), 1, s.size(), f);
	std::fclose(f);
}

}  // namespace sacd_test
