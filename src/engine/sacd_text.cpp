// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/sacd_text.h"

#include <cstdio>
#include <cstring>
#include <utility>

#include "sacd_disc.h"
#include "sacd_media.h"
#include "scarletbook.h"

namespace arietta {

namespace {

// How many bytes the UTF-8 character starting at s[i] has, or 0 if there is no valid one there.
size_t utf8_length(const std::string& s, size_t i) {
	const auto c = (unsigned char)s[i];
	size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
	if (n == 0 || i + n > s.size()) return 0;
	uint32_t code = n == 1 ? c : c & (0xFF >> (n + 1));
	for (size_t k = 1; k < n; ++k) {
		const auto next = (unsigned char)s[i + k];
		if ((next & 0xC0) != 0x80) return 0;
		code = (code << 6) | (next & 0x3F);
	}
	static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
	if (code < least[n] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return 0;
	return n;
}

std::string fixed_field(const char* field, size_t size) {
	return clean_disc_text(std::string(field, strnlen(field, size)));
}

// The same name, whatever the capitals and the spaces (ASCII is all that is compared without them).
bool same_name(const std::string& a, const std::string& b) {
	const auto plain = [](const std::string& s) {
		std::string out;
		for (const char c : s)
			if (c != ' ') out.push_back(c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c);
		return out;
	};
	return plain(a) == plain(b);
}

std::string genre_name(const genre_table_t& g) {
	// Category 1 is the general table; its first two entries mean "not used" and "not defined".
	if (g.category != 1 || g.genre < 2 || g.genre > MAX_GENRE_COUNT) return {};
	// The names as people write them in tags, where the disc format's own table differs.
	const std::string name = album_genre[g.genre];
	if (name == "Pop Music") return "Pop";
	if (name == "Rock Music") return "Rock";
	if (name == "RAP") return "Rap";
	if (name == "Sound Track") return "Soundtrack";
	return name;
}

}  // namespace

std::string clean_disc_text(const std::string& raw) {
	std::string out;
	out.reserve(raw.size());
	bool space = false;
	for (size_t i = 0; i < raw.size();) {
		const size_t n = utf8_length(raw, i);
		if (n == 0) {                              // not UTF-8: the byte as a character of ISO 8859-1
			const auto c = (unsigned char)raw[i++];
			if (c < 0xA0) {                        // control characters of that set
				space = true;
				continue;
			}
			if (space && !out.empty()) out.push_back(' ');
			space = false;
			out.push_back((char)(0xC0 | (c >> 6)));
			out.push_back((char)(0x80 | (c & 0x3F)));
			continue;
		}
		const auto c = (unsigned char)raw[i];
		const bool blank = n == 1 && (c <= 0x20 || c == 0x7F);
		const bool wide_blank = n == 3 && raw.compare(i, 3, "\xE3\x80\x80") == 0;      // the wide space of East Asian text
		const bool no_break = n == 2 && raw.compare(i, 2, "\xC2\xA0") == 0;
		if (blank || wide_blank || no_break) {
			space = true;
		} else {
			if (space && !out.empty()) out.push_back(' ');
			space = false;
			out.append(raw, i, n);
		}
		i += n;
	}
	return out;
}

const SacdAreaText* SacdDiscText::find(TrackRef::Area area) const {
	for (const SacdAreaText& a : areas)
		if (a.area == area) return &a;
	return nullptr;
}

SacdDiscText sacd_text_of(sacd_disc_t& disc, bool durations) {
	SacdDiscText t;
	scarletbook_handle_t* sb = disc.get_handle();
	if (!sb || !sb->master_toc) return t;
	const master_toc_t& toc = *sb->master_toc;
	t.album = clean_disc_text(sb->master_text.album_title);
	t.album_artist = clean_disc_text(sb->master_text.album_artist);
	t.album_publisher = clean_disc_text(sb->master_text.album_publisher);
	t.album_copyright = clean_disc_text(sb->master_text.album_copyright);
	t.disc_title = clean_disc_text(sb->master_text.disc_title);
	t.disc_artist = clean_disc_text(sb->master_text.disc_artist);
	t.disc_publisher = clean_disc_text(sb->master_text.disc_publisher);
	t.disc_copyright = clean_disc_text(sb->master_text.disc_copyright);
	t.album_catalog_number = fixed_field(toc.album_catalog_number, sizeof toc.album_catalog_number);
	t.disc_catalog_number = fixed_field(toc.disc_catalog_number, sizeof toc.disc_catalog_number);
	if (toc.album_set_size > 1 && toc.album_sequence_number >= 1 && toc.album_sequence_number <= toc.album_set_size) {
		t.disc_number = toc.album_sequence_number;
		t.disc_total = toc.album_set_size;
	}
	if (toc.disc_date_year >= 1000 && toc.disc_date_year <= 9999) {
		char date[16];
		if (toc.disc_date_month >= 1 && toc.disc_date_month <= 12 && toc.disc_date_day >= 1 && toc.disc_date_day <= 31)
			std::snprintf(date, sizeof date, "%04d-%02d-%02d", (int)toc.disc_date_year, (int)toc.disc_date_month, (int)toc.disc_date_day);
		else if (toc.disc_date_month >= 1 && toc.disc_date_month <= 12)
			std::snprintf(date, sizeof date, "%04d-%02d", (int)toc.disc_date_year, (int)toc.disc_date_month);
		else
			std::snprintf(date, sizeof date, "%04d", (int)toc.disc_date_year);
		t.date = date;
	}
	for (const genre_table_t& g : toc.disc_genre)
		if (t.genre.empty()) t.genre = genre_name(g);
	for (const genre_table_t& g : toc.album_genre)
		if (t.genre.empty()) t.genre = genre_name(g);

	for (const area_id_e id : {AREA_TWOCH, AREA_MULCH}) {
		scarletbook_area_t* area = disc.get_area(id);
		const uint32_t count = disc.get_tracks(id);
		if (!area || !area->area_toc || count == 0) continue;
		SacdAreaText a;
		a.area = id == AREA_TWOCH ? TrackRef::Area::Stereo : TrackRef::Area::Multichannel;
		a.channels = area->area_toc->channel_count;
		a.dst = area->area_toc->frame_format == FRAME_FORMAT_DST;
		if (durations) disc.select_area(id);
		for (uint32_t i = 0; i < count; ++i) {
			SacdTrackText tr;
			const auto& text = area->area_track_text[i];
			tr.title = clean_disc_text(text.track_type_title);
			tr.performer = clean_disc_text(text.track_type_performer);
			tr.composer = clean_disc_text(text.track_type_composer);
			tr.songwriter = clean_disc_text(text.track_type_songwriter);
			tr.arranger = clean_disc_text(text.track_type_arranger);
			tr.message = clean_disc_text(text.track_type_message);
			if (area->area_isrc_genre) {
				const isrc_t& code = area->area_isrc_genre->isrc[i];
				std::string isrc = fixed_field(code.country_code, sizeof(isrc_t));
				if (isrc.size() == sizeof(isrc_t) && isrc.find(' ') == std::string::npos) tr.isrc = isrc;
				tr.genre = genre_name(area->area_isrc_genre->track_genre[i]);
			}
			if (durations) tr.seconds = disc.get_duration(i);
			a.tracks.push_back(std::move(tr));
		}
		t.areas.push_back(std::move(a));
	}
	// Some discs have the album's title and artist the wrong way round ("Northern Lights" by
	// "Glass Harbour" as an album called "Glass Harbour" by "Northern Lights"). The tracks tell: if every track that
	// names its performer names the same one, and that is the album's "title" and not its "artist",
	// the two are swapped back.
	std::string performer;
	bool agree = true;
	for (const SacdAreaText& a : t.areas)
		for (const SacdTrackText& track : a.tracks) {
			if (track.performer.empty()) continue;
			if (performer.empty()) performer = track.performer;
			else agree = agree && same_name(performer, track.performer);
		}
	if (agree && !performer.empty()) {
		if (!t.album.empty() && !t.album_artist.empty() && same_name(performer, t.album) && !same_name(performer, t.album_artist)) {
			std::swap(t.album, t.album_artist);
			t.swapped_back = true;
		}
		if (!t.disc_title.empty() && !t.disc_artist.empty() && same_name(performer, t.disc_title) && !same_name(performer, t.disc_artist)) {
			std::swap(t.disc_title, t.disc_artist);
			t.swapped_back = true;
		}
	}
	return t;
}

bool read_sacd_text(const std::string& path, SacdDiscText& out, std::string* error) {
	sacd_media_file_t media;
	if (!media.open(path.c_str())) {
		if (error) *error = "cannot open " + path;
		return false;
	}
	sacd_disc_t disc;
	if (!disc.open(&media, MODE_MULTI_TRACK)) {
		if (error) *error = "not a readable SACD image: " + path;
		return false;
	}
	out = sacd_text_of(disc, true);
	disc.close();
	return true;
}

}  // namespace arietta
