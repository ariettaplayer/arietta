/*
* MPD SACD Decoder plugin
* Copyright (c) 2017-2023 Maxim V.Anisiutkin <maxim.anisiutkin@gmail.com>
*
* This module partially uses code from SACD Ripper http://code.google.com/p/sacd-ripper/ project
*
* This program is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with FFmpeg; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*/

#include <algorithm>
#include <cmath>
#include <iconv.h>
#include <string>
#include <vector>
#include <malloc.h>
#include <string.h>
#include "sacd_disc.h"
#include "tag/Type.hxx"

static inline int has_two_channel(scarletbook_handle_t* handle) {
	return handle->twoch_area_idx != -1;
}

static inline int has_multi_channel(scarletbook_handle_t* handle) {
	return handle->mulch_area_idx != -1;
}

static inline int has_both_channels(scarletbook_handle_t* handle) {
	return handle->twoch_area_idx != -1 && handle->mulch_area_idx != -1;
}

static inline area_toc_t* get_two_channel(scarletbook_handle_t* handle) {
	return handle->twoch_area_idx == -1 ? 0 : handle->area[handle->twoch_area_idx].area_toc;
}

static inline area_toc_t* get_multi_channel(scarletbook_handle_t* handle) {
	return handle->mulch_area_idx == -1 ? 0 : handle->area[handle->mulch_area_idx].area_toc;
}

// Arietta: rewritten. The names the converter is asked for are ones it knows: upstream's names for
// Korean and Chinese text ("KSC5601.1987-0", "GB2312.1980-0") are names of fonts, which no converter
// takes, so such text came out as its raw bytes; and "ISO646-JP" for ISO 646 turned a backslash into
// a yen sign. Several names are tried, since converters differ in which they have. Text that is not
// valid in the character set the disc declares (accented letters on a disc that says ISO 646 are
// common) is read as ISO 8859-1, so what comes out is always valid UTF-8.
static inline bool convert_with(const char* name, const char* instring, size_t insize, std::string& utf8_string) {
	iconv_t conv = iconv_open("UTF-8", name);
	if (conv == (iconv_t)-1) {
		return false;
	}
	std::string out(4 * insize + 8, '\0');
	char* inbuf = const_cast<char*>(instring);
	size_t inbytesleft = insize;
	char* outbuf = out.data();
	size_t outbytesleft = out.size();
	const bool ok = iconv(conv, &inbuf, &inbytesleft, &outbuf, &outbytesleft) != (size_t)-1 && inbytesleft == 0;
	iconv_close(conv);
	if (ok) {
		out.resize(out.size() - outbytesleft);
		utf8_string = std::move(out);
	}
	return ok;
}

static inline std::string charset_convert(const char* instring, size_t insize, uint8_t codepage_index) {
	static const char* const names[8][4] = {
		{"US-ASCII", nullptr, nullptr, nullptr},                 // not said: plain text, or see below
		{"US-ASCII", nullptr, nullptr, nullptr},                 // ISO 646, the international version
		{"ISO-8859-1", nullptr, nullptr, nullptr},
		{"SHIFT_JISX0213", "CP932", "SHIFT_JIS", nullptr},       // RIS 506, "Music Shift-JIS"
		{"CP949", "EUC-KR", nullptr, nullptr},                   // KS C 5601
		{"GBK", "GB2312", "EUC-CN", nullptr},                    // GB 2312
		{"BIG5", "CP950", nullptr, nullptr},
		{"ISO-8859-1", nullptr, nullptr, nullptr},
	};
	std::string utf8_string;
	if (codepage_index < 8) {
		for (const char* name : names[codepage_index]) {
			if (name && convert_with(name, instring, insize, utf8_string)) {
				return utf8_string;
			}
		}
	}
	// Every byte is a character of ISO 8859-1: written out by hand, so that nothing can fail here.
	utf8_string.clear();
	for (size_t i = 0; i < insize; i++) {
		const unsigned char c = (unsigned char)instring[i];
		if (c < 0x80) {
			utf8_string.push_back((char)c);
		}
		else {
			utf8_string.push_back((char)(0xC0 | (c >> 6)));
			utf8_string.push_back((char)(0x80 | (c & 0x3F)));
		}
	}
	return utf8_string;
}

// Arietta: text stored `offset` bytes into a TOC block, never reading beyond `limit` bytes from `base`.
static inline std::string text_at(const void* base, size_t offset, size_t limit, uint8_t codepage_index) {
	if (offset >= limit) {
		return std::string();
	}
	const char* text = (const char*)base + offset;
	return charset_convert(text, strnlen(text, limit - offset), codepage_index);
}

static inline int get_channel_count(audio_frame_info_t* frame_info) {
  if (frame_info->channel_bit_2 == 1 && frame_info->channel_bit_3 == 0) {
		return 6;
  }
  else if (frame_info->channel_bit_2 == 0 && frame_info->channel_bit_3 == 1) {
		return 5;
  }
  else {
		return 2;
  }
}

sacd_disc_t::sacd_disc_t() {
	sacd_media = nullptr;
	mode = MODE_MULTI_TRACK;
	sb_handle.master_data = nullptr;
	sb_handle.twoch_area_idx = -1;
	sb_handle.mulch_area_idx = -1;
	sb_handle.area_count = 0;
	track_area = AREA_BOTH;
	// Arietta: upstream left the members below without a value.
	sel_track_index = 0;
	sel_track_start_lsn = 0;
	sel_track_length_lsn = 0;
	sel_track_current_lsn = 0;
	channel_count = 0;
	is_emaster = false;
	is_dst_encoded = false;
	memset(&audio_sector, 0, sizeof(audio_sector));
	memset(&frame, 0, sizeof(frame));
	packet_info_idx = 0;
	frame_info_idx = 0;
	due = start_due = -1;
	follow = turned_away = 0;
	looked_ahead = made_otherwise = false;
	frame_lsn = 0;
	lost = false;
	lost_lsn = lost_sectors = lost_begun = silent_given = silent_due = 0;
	memset(sector_buffer, 0, sizeof(sector_buffer));
	sector_size = 0;
	sector_bad_reads = 0;
	buffer = sector_buffer;
	buffer_offset = 0;
}

sacd_disc_t::~sacd_disc_t() {
	sacd_disc_t::close();
}

scarletbook_handle_t* sacd_disc_t::get_handle() {
	return &sb_handle;
}

scarletbook_area_t* sacd_disc_t::get_area(area_id_e area_id) {
	switch (area_id) {
	case AREA_TWOCH:
		if (sb_handle.twoch_area_idx != -1) {
			return &sb_handle.area[sb_handle.twoch_area_idx];
		}
		break;
	case AREA_MULCH:
		if (sb_handle.mulch_area_idx != -1) {
			return &sb_handle.area[sb_handle.mulch_area_idx];
		}
		break;
	default:
		break;
	}
	return nullptr;
}

uint32_t sacd_disc_t::get_tracks() {
	return get_tracks(track_area);
}

uint32_t sacd_disc_t::get_tracks(area_id_e area_id) {
	scarletbook_area_t* area = get_area(area_id);
	if (area) {
		return get_area(area_id)->area_toc->track_count;
	}
	return 0;
}

area_id_e sacd_disc_t::get_track_area_id() {
	return track_area;
}

uint32_t sacd_disc_t::get_track_index() {
	return sel_track_index;
}

uint32_t sacd_disc_t::get_track_length_lsn() {
	return sel_track_length_lsn;
}

uint32_t sacd_disc_t::get_channels() {
	return get_area(track_area) ? get_area(track_area)->area_toc->channel_count : 0;
}

uint32_t sacd_disc_t::get_loudspeaker_config() {
	return get_area(track_area) ? get_area(track_area)->area_toc->loudspeaker_config : 0;
}

uint32_t sacd_disc_t::get_samplerate() {
	return SACD_SAMPLING_FREQUENCY;
}

uint16_t sacd_disc_t::get_framerate() {
	return 75;
}

uint64_t sacd_disc_t::get_size() {
	return (uint64_t)sel_track_length_lsn * (uint64_t)sector_size;
}

uint64_t sacd_disc_t::get_offset() {
	return (uint64_t)sel_track_current_lsn * (uint64_t)sector_size;
}

double sacd_disc_t::get_duration() {
	return get_duration(sel_track_index);
}

double sacd_disc_t::get_duration(uint32_t track_index) {
	scarletbook_area_t* area = get_area(track_area);
	double track_duration = 0.0;
	if (area && area->area_tracklist_time) {
		if (track_index < area->area_toc->track_count) {
			// Arietta: a track lasts until the next one starts (see select_track). The last track keeps
			// the length listed for it, which reaches the end of the area.
			if (track_index + 1 < area->area_toc->track_count) {
				const area_tracklist_time_start_t& a = area->area_tracklist_time->start[track_index];
				const area_tracklist_time_start_t& b = area->area_tracklist_time->start[track_index + 1];
				const int frames = ((b.minutes * 60 + b.seconds) * 75 + b.frames) - ((a.minutes * 60 + a.seconds) * 75 + a.frames);
				if (frames > 0) {
					return frames / 75.0;
				}
			}
			area_tracklist_time_duration_t duration = area->area_tracklist_time->duration[track_index];
			track_duration = duration.minutes * 60.0 + duration.seconds * 1.0 + duration.frames / 75.0;
		}
	}
	return track_duration;
}

void sacd_disc_t::get_info(uint32_t track_index, TagHandler& handler) {
	scarletbook_area_t* area = get_area(track_area);
	if (!(area != nullptr && track_index < get_tracks(track_area))) {
		return;
	}
	std::string tag_value;
	if (get_handle()->master_toc->album_set_size > 1) {
		if (get_handle()->master_toc->album_sequence_number > 0) {
			tag_value = std::to_string((int)get_handle()->master_toc->album_sequence_number);
			handler.OnTag(TAG_DISC, tag_value.c_str());
		}
	}
	scarletbook_handle_t* sb = get_handle();
	if (sb->master_toc->disc_date_year > 0) {
		tag_value = std::to_string((int)sb->master_toc->disc_date_year);
		/*
		if (sb->master_toc->disc_date_month > 0) {
			tag_value += "-";
			if (sb->master_toc->disc_date_month < 10) {
				tag_value += "0";
			}
			tag_value += to_string(sb->master_toc->disc_date_month);
			if (sb->master_toc->disc_date_day > 0) {
				tag_value += "-";
				if (sb->master_toc->disc_date_day < 10) {
					tag_value += "0";
				}
				tag_value += to_string(sb->master_toc->disc_date_day);
			}
		}
		*/
		handler.OnTag(TAG_DATE, tag_value.c_str());
	}
	if (!sb->master_text.album_title.empty()) {
		tag_value  = sb->master_text.album_title;
		tag_value += " (";
		tag_value += (get_track_area_id() == AREA_TWOCH) ? "2CH" : "MCH";
		tag_value += "-";
		tag_value += is_dst() ? "DST" : "DSD";
		tag_value += ")";
		handler.OnTag(TAG_ALBUM, tag_value.c_str());
	}
	if (!sb->master_text.album_artist.empty()) {
		handler.OnTag(TAG_ARTIST, sb->master_text.album_artist.c_str());
	}
	if (!area->area_track_text[track_index].track_type_title.empty()) {
		char track_number_string[4];
		sprintf(track_number_string, "%02d", track_index + 1);
		tag_value  = (get_track_area_id() == AREA_TWOCH) ? "2CH" : "MCH";
		tag_value += " - ";
		tag_value += track_number_string;
		tag_value += " - ";
		tag_value += area->area_track_text[track_index].track_type_title;
		handler.OnTag(TAG_TITLE, tag_value.c_str());
	}
	if (!area->area_track_text[track_index].track_type_composer.empty()) {
		handler.OnTag(TAG_COMPOSER, area->area_track_text[track_index].track_type_composer.c_str());
	}
	if (!area->area_track_text[track_index].track_type_performer.empty()) {
		handler.OnTag(TAG_PERFORMER, area->area_track_text[track_index].track_type_performer.c_str());
	}
	if (!area->area_track_text[track_index].track_type_message.empty()) {
		handler.OnTag(TAG_COMMENT, area->area_track_text[track_index].track_type_message.c_str());
	}
	if (area->area_isrc_genre) {
		if (area->area_isrc_genre->track_genre[track_index].category == 1) {
			uint8_t genre = area->area_isrc_genre->track_genre[track_index].genre;
			if (genre > 0 && genre <= MAX_GENRE_COUNT) {   // Arietta: stay inside the genre table
				handler.OnTag(TAG_GENRE, album_genre[genre]);
			}
		}
	}
}

bool sacd_disc_t::is_dst() {
	return is_dst_encoded;
}

void sacd_disc_t::set_emaster(bool emaster) {
	// Arietta: kept for the reader interface. Track boundaries no longer depend on it (see select_track).
	is_emaster = emaster;
}

bool sacd_disc_t::open(sacd_media_t* _sacd_media, open_mode_e _mode) {
	follow = 0;
	made_otherwise = false;
	sacd_media = _sacd_media;
	mode = _mode;
	sb_handle.master_data = nullptr;
	sb_handle.area_count = 0;
	sb_handle.twoch_area_idx = -1;
	sb_handle.mulch_area_idx = -1;
	sb_handle.area[0].area_data = nullptr;
	sb_handle.area[1].area_data = nullptr;
	char sacdmtoc[8];
	sector_size = 0;
	sector_bad_reads = 0;
	sacd_media->set_base(0);
	if (!sacd_media->seek((uint64_t)START_OF_MASTER_TOC * (uint64_t)SACD_LSN_SIZE)) {
		return false;
	}
	if (sacd_media->read(sacdmtoc, 8) == 8) {
		if (memcmp(sacdmtoc, "SACDMTOC", 8) == 0) {
			sector_size = SACD_LSN_SIZE;
			buffer = sector_buffer;
		}
	}
	if (!sacd_media->seek((uint64_t)START_OF_MASTER_TOC * (uint64_t)SACD_PSN_SIZE + 12)) {
		return false;
	}
	if (sacd_media->read(sacdmtoc, 8) == 8) {
		if (memcmp(sacdmtoc, "SACDMTOC", 8) == 0) {
			sector_size = SACD_PSN_SIZE;
			buffer = sector_buffer + 12;
		}
	}
	if (sector_size == 0) {
		// Arietta: some ISOs carry 65536 extra sectors (128 MiB) in front of a standard image;
		// their internal addresses are relative to the image, so read it through a base offset.
		constexpr int64_t EXTRA_SECTORS = 65536;
		if (sacd_media->seek((uint64_t)(EXTRA_SECTORS + START_OF_MASTER_TOC) * (uint64_t)SACD_LSN_SIZE) &&
		    sacd_media->read(sacdmtoc, 8) == 8 && memcmp(sacdmtoc, "SACDMTOC", 8) == 0) {
			sacd_media->set_base(EXTRA_SECTORS * SACD_LSN_SIZE);
			sector_size = SACD_LSN_SIZE;
			buffer = sector_buffer;
		}
	}
	if (!sacd_media->seek(0)) {
		return false;
	}
	if (sector_size == 0) {
		return false;
	}
	if (!read_master_toc()) {
		close();
		return false;
	}
	if (sb_handle.master_toc->area_1_toc_1_start) {
		if (sb_handle.area[sb_handle.area_count].area_data) {
			free(sb_handle.area[sb_handle.area_count].area_data);
			sb_handle.area[sb_handle.area_count].area_data = 0;
		}
		sb_handle.area[sb_handle.area_count].area_data = (uint8_t*)malloc(sb_handle.master_toc->area_1_toc_size * SACD_LSN_SIZE);
		if (!sb_handle.area[sb_handle.area_count].area_data || sb_handle.master_toc->area_1_toc_size == 0) {
			close();
			return false;
		}
		sb_handle.area[sb_handle.area_count].area_data_size = (size_t)sb_handle.master_toc->area_1_toc_size * SACD_LSN_SIZE;
		if (!read_blocks_raw(sb_handle.master_toc->area_1_toc_1_start, sb_handle.master_toc->area_1_toc_size, sb_handle.area[sb_handle.area_count].area_data)) {
			sb_handle.master_toc->area_1_toc_1_start = 0;
		}
		else {
			if (read_area_toc(sb_handle.area_count)) {
				sb_handle.area_count++;
			}
		}
	}
	if (sb_handle.master_toc->area_2_toc_1_start) {
		if (sb_handle.area[sb_handle.area_count].area_data) {
			free(sb_handle.area[sb_handle.area_count].area_data);
			sb_handle.area[sb_handle.area_count].area_data = 0;
		}
		sb_handle.area[sb_handle.area_count].area_data = (uint8_t*)malloc(sb_handle.master_toc->area_2_toc_size * SACD_LSN_SIZE);
		if (!sb_handle.area[sb_handle.area_count].area_data || sb_handle.master_toc->area_2_toc_size == 0) {
			close();
			return false;
		}
		sb_handle.area[sb_handle.area_count].area_data_size = (size_t)sb_handle.master_toc->area_2_toc_size * SACD_LSN_SIZE;
		if (!read_blocks_raw(sb_handle.master_toc->area_2_toc_1_start, sb_handle.master_toc->area_2_toc_size, sb_handle.area[sb_handle.area_count].area_data)) {
			// Arietta: an image cut short before the second area's table keeps its first area
			// (upstream closed the disc and said it was open).
			sb_handle.master_toc->area_2_toc_1_start = 0;
			free(sb_handle.area[sb_handle.area_count].area_data);
			sb_handle.area[sb_handle.area_count].area_data = 0;
			if (sb_handle.area_count > 0) return true;
			close();
			return false;
		}
		if (read_area_toc(sb_handle.area_count)) {
			sb_handle.area_count++;
		}
	}
	return true;
}

bool sacd_disc_t::close() {
	if (has_two_channel(&sb_handle)) {
		free_area(&sb_handle.area[sb_handle.twoch_area_idx]);
		if (sb_handle.area[sb_handle.twoch_area_idx].area_data) {
			free(sb_handle.area[sb_handle.twoch_area_idx].area_data);
			sb_handle.area[sb_handle.twoch_area_idx].area_data = nullptr;
		}
		sb_handle.twoch_area_idx = -1;
	}
	if (has_multi_channel(&sb_handle))	{
		free_area(&sb_handle.area[sb_handle.mulch_area_idx]);
		if (sb_handle.area[sb_handle.mulch_area_idx].area_data) {
			free(sb_handle.area[sb_handle.mulch_area_idx].area_data);
			sb_handle.area[sb_handle.mulch_area_idx].area_data = nullptr;
		}
		sb_handle.mulch_area_idx = -1;
	}
	sb_handle.area_count = 0;
	// Arietta: also covers an area whose TOC was read but rejected, and drops the pointers into the freed data.
	for (int i = 0; i < 2; i++) {
		if (sb_handle.area[i].area_data) {
			free(sb_handle.area[i].area_data);
		}
		sb_handle.area[i].area_data = nullptr;
		sb_handle.area[i].area_data_size = 0;
		sb_handle.area[i].area_toc = nullptr;
		sb_handle.area[i].area_tracklist_offset = nullptr;
		sb_handle.area[i].area_tracklist_time = nullptr;
		sb_handle.area[i].area_text = nullptr;
		sb_handle.area[i].area_isrc_genre = nullptr;
	}
	if (sb_handle.master_data) {
		free(sb_handle.master_data);
		sb_handle.master_data = nullptr;
	}
	sb_handle.master_toc = nullptr;
	sb_handle.master_man = nullptr;
	return true;
}

void sacd_disc_t::select_area(area_id_e area_id) {
	track_area = area_id;
	is_dst_encoded = get_area(area_id) ? get_area(area_id)->area_toc->frame_format == FRAME_FORMAT_DST : false;
}

// Arietta: a time of the disc's lists or its sectors as a number of frames.
template <class Time>
static int64_t frames_of(const Time& time) {
	return ((int64_t)time.minutes * 60 + time.seconds) * 75 + time.frames;
}

bool sacd_disc_t::select_track(uint32_t track_index, area_id_e area_id, uint32_t offset) {
	scarletbook_area_t* area = get_area(area_id);
	if (area != nullptr && area->area_tracklist_offset != nullptr && track_index < get_tracks(area_id)) {
		sel_track_index = track_index;
		track_area = area_id;
		// Arietta: one fixed layout instead of upstream's two (chosen by an "edited master" switch that
		// Arietta never set). A track runs from its own first sector to the sector in which the next
		// track starts, so the audio between tracks plays as the end of the earlier track and tracks
		// played in order give the area without a gap or a repeat. The first track starts at its listed
		// start, not at the lead-in. The last track runs to the last sector of the area.
		const area_tracklist_offset_t* list = area->area_tracklist_offset;
		const uint32_t tracks = get_tracks(area_id);
		sel_track_start_lsn = list->track_start_lsn[track_index];
		uint32_t last_lsn;
		if (track_index + 1 < tracks && list->track_start_lsn[track_index + 1] > sel_track_start_lsn) {
			last_lsn = list->track_start_lsn[track_index + 1];
		}
		else if (track_index + 1 == tracks && area->area_toc->track_end >= sel_track_start_lsn) {
			last_lsn = area->area_toc->track_end;
		}
		else {
			// a track list that is not in ascending order: fall back to the listed length
			last_lsn = sel_track_start_lsn + list->track_length_lsn[track_index] - (list->track_length_lsn[track_index] ? 1 : 0);
		}
		sel_track_length_lsn = last_lsn - sel_track_start_lsn + 1;
		sel_track_current_lsn = sel_track_start_lsn + offset;
		channel_count = area->area_toc->channel_count;
		memset(&audio_sector, 0, sizeof(audio_sector));
		memset(&frame, 0, sizeof(frame));
		packet_info_idx = 0;
		frame_info_idx = 0;
		lost = false;
		silent_due = 0;
		looked_ahead = false;
		turned_away = 0;
		frame_lsn = sel_track_current_lsn;
		due = start_due = -1;
		if (offset == 0 && area->area_tracklist_time) {
			start_due = frames_of(area->area_tracklist_time->start[track_index]);
		}
		sacd_media->seek((uint64_t)sel_track_current_lsn * (uint64_t)sector_size);
		return true;
	}
	return false;
}

// Arietta: everything the tracks of an area hold, as one stream. Tracks read one after the other
// give exactly the same frames (the tests check this).
bool sacd_disc_t::select_whole_area(area_id_e area_id) {
	if (!select_track(0, area_id, 0)) {
		return false;
	}
	scarletbook_area_t* area = get_area(area_id);
	if (area->area_toc->track_end < sel_track_start_lsn) {
		return false;
	}
	sel_track_length_lsn = area->area_toc->track_end - sel_track_start_lsn + 1;
	return true;
}

// Arietta: a frame of plain DSD, bytes a channel (Scarlet Book: 1/75 s at 2.8224 MHz).
static constexpr uint32_t kPlainFrame = 4704;

// Arietta: how many frames begin in a sector on average (in plain DSD always about the same, in DST
// as small or large as they are), by the selected track's length in sectors and in time.
double sacd_disc_t::frames_per_sector() {
	scarletbook_area_t* area = get_area(track_area);
	double sectors = 0.0;
	if (area && area->area_tracklist_offset) {
		const uint32_t begin = area->area_tracklist_offset->track_start_lsn[sel_track_index];
		const bool last = sel_track_index + 1 >= get_tracks(track_area);
		const uint32_t end = last ? area->area_toc->track_end + 1 : area->area_tracklist_offset->track_start_lsn[sel_track_index + 1];
		sectors = end > begin ? (double)(end - begin) : 0.0;
	}
	const double frames = get_duration() * 75.0;
	return sectors > 0.0 && frames > 0.0 ? std::min(frames / sectors, 7.0) : 0.2;
}

// Arietta: the sector just passed gave nothing, and the frame that lay across its beginning is lost with
// it. While nothing says how much is missing, silence is given for less than there most likely was
// (the frame that begins next says the rest), so that a long stretch is not read in one go: at once where
// sectors cannot be read (a disk may take seconds over each), else from the thousandth on.
bool sacd_disc_t::lose_sector(bool unread) {
	if (frame.started || !lost) {
		doubt(sel_track_current_lsn);
		lost_sectors = 0;
		lost_begun = frame.started ? 1 : 0;
		silent_given = 0;
		if (due < 0) {
			due = start_due;
		}
		frame.started = false;
	}
	lost_sectors++;
	const double most_likely = unread || lost_sectors >= 1000 ? lost_sectors * frames_per_sector() : 0.0;
	if (silent_given >= lost_begun + (uint32_t)(most_likely * (is_dst_encoded ? 0.5 : 0.75))) {
		return false;
	}
	silent_given++;
	if (due >= 0) {
		due++;
	}
	return true;
}

// Arietta: the sector just passed cannot be read or is none of the area's. True where a frame was made of
// what was there before it: the one put together so far where it was whole, else a silent one.
bool sacd_disc_t::pass_over(uint8_t* frame_data, size_t* frame_size, frame_type_e* frame_type, bool unread) {
	buffer_offset = 0;
	packet_info_idx = 0;
	memset(&audio_sector, 0, sizeof(audio_sector));
	if (frame.started && !frame.dst_encoded && frame.size == (int)(channel_count * kPlainFrame) && (size_t)frame.size <= *frame_size) {
		memcpy(frame_data, frame.data, frame.size);
		*frame_size = frame.size;
		*frame_type = FRAME_DSD;
		frame.started = false;
		if (due >= 0) {
			due++;
		}
		silent_due = lose_sector(unread) ? 1 : 0;
		return true;
	}
	*frame_type = FRAME_INVALID;
	return lose_sector(unread);
}

// Arietta: from this sector on something may be missing that nothing has shown yet. The frame being put
// together goes on, and the next one that begins tells by its number.
void sacd_disc_t::doubt(uint32_t since_lsn) {
	if (!lost) {
		lost = true;
		lost_lsn = since_lsn;
		lost_sectors = lost_begun = silent_given = 0;
	}
}

// Arietta: whether a frame of this number can be the next to begin behind what was lost: not before that,
// and no further on than as many sectors hold frames (7 at most).
bool sacd_disc_t::may_be(int64_t number) {
	const int64_t first = due - silent_given;
	return due >= 0 && number >= first && number <= first + 7 * ((int64_t)(sel_track_current_lsn - lost_lsn) + 2);
}

// Arietta: the silent frames still missing before a frame of this number (-1: not known). Negative where
// more were given than were missing. Where the time code says nothing that can be, as many as lie in so
// many sectors on average.
int64_t sacd_disc_t::missing_before(int64_t number) {
	if (may_be(number)) {
		return number - due;
	}
	return std::max<int64_t>(0, (int64_t)lost_begun + std::llround(lost_sectors * frames_per_sector()) - silent_given);
}

// Arietta: the number of a frame that begins in the sector just read; -1 where it says none.
int64_t sacd_disc_t::number_in_sector(int idx) {
	if (idx >= audio_sector.header.frame_info_count) {
		return -1;
	}
	const auto& time = audio_sector.frame[idx].timecode;
	return time.seconds < 60 && time.frames < 75 ? frames_of(time) : -1;
}

// Arietta: whether the sector just read is one of the area's. Garbage (another file's data in a damaged
// copy) often passes for a sector of packets; its frames would be counted as the music's, and all behind it
// would come late or early. A sector whose first frame has the number that is due is the area's however it
// looks. Another is not, where it is put together as no sector is, or the next ones do not go on from it. That
// is asked only of a disc whose numbers follow one another; any other is read as it comes.
bool sacd_disc_t::is_the_areas() {
	const audio_frame_header_t& header = audio_sector.header;
	if (header.packet_info_count == 0) {   // nothing in it (zeros, where a copy was made of what could be read)
		if (frame.started) {
			doubt(sel_track_current_lsn);
		}
		return frame.started;
	}
	int starts = 0;
	size_t bytes = AUDIO_SECTOR_HEADER_SIZE + header.packet_info_count * AUDIO_PACKET_INFO_SIZE + header.frame_info_count * (header.dst_encoded ? AUDIO_FRAME_INFO_SIZE : AUDIO_FRAME_INFO_SIZE - 1);
	bool as_made = (header.dst_encoded != 0) == is_dst_encoded;
	for (int i = 0; i < header.packet_info_count; i++) {
		const audio_packet_info_t& packet = audio_sector.packet[i];
		bytes += packet.packet_length;
		starts += packet.data_type == DATA_TYPE_AUDIO && packet.frame_start;
		as_made = as_made && (packet.data_type == DATA_TYPE_AUDIO || packet.data_type == DATA_TYPE_SUPPLEMENTARY || packet.data_type == DATA_TYPE_PADDING);
	}
	as_made = made_otherwise || (as_made && bytes <= SACD_LSN_SIZE && starts == header.frame_info_count);
	if (header.frame_info_count == 0) {
		if (due < 0 && start_due >= 0 && !frame.started) {   // (a track begins with a sector in which a frame does)
			doubt(sel_track_current_lsn);
			due = start_due;
		}
		if (as_made || !numbers_follow()) {
			return true;
		}
		if (starts > 0 || !frame.started) {
			return false;
		}
		doubt(sel_track_current_lsn);   // (the frame it may belong to is given as it comes out)
		return true;
	}
	const int64_t number = number_in_sector(0), next = due >= 0 ? due : start_due;
	if (next < 0 || number == next + (frame.started ? 1 : 0) || (lost && as_made && may_be(number))) {
		made_otherwise = made_otherwise || (next >= 0 && !as_made);
		turned_away = 0;
		return true;
	}
	// (Eight sectors of garbage in a row do not look like the area's: then its numbers go on in another way.)
	if (!numbers_follow() || (as_made && turned_away >= 8) || (number >= 0 && goes_on(number + header.frame_info_count))) {
		return true;
	}
	turned_away = as_made ? turned_away + 1 : 0;
	return false;
}

// Arietta: whether the next frame that begins behind this sector has this number. Reading goes on where it was.
bool sacd_disc_t::goes_on(int64_t number) {
	const uint32_t end = std::min(sel_track_start_lsn + sel_track_length_lsn, sel_track_current_lsn + 16);
	uint32_t next = 0;
	bool unread = false, found = false;
	for (uint32_t at = sel_track_current_lsn; at < end && !found && !unread; at++) {
		found = frame_beginning_in(at, next, &unread);
	}
	sacd_media->seek((uint64_t)sel_track_current_lsn * (uint64_t)sector_size);
	return found && next == number;
}

// Arietta: whether this disc numbers its frames one after the other: seen while it was read, or, where the
// first sectors of a track are in doubt already, by three in a row in which frames begin, in those ahead or
// further on in the track.
bool sacd_disc_t::numbers_follow() {
	if (follow >= 2 || looked_ahead) {
		return follow >= 2;
	}
	looked_ahead = true;
	const uint32_t end = sel_track_start_lsn + sel_track_length_lsn;
	for (uint32_t part = 0; part < 4 && follow < 2; part++) {
		const uint32_t from = part == 0 ? sel_track_current_lsn : sel_track_start_lsn + (uint32_t)((uint64_t)sel_track_length_lsn * part / 4);
		uint32_t next = 0;
		int in_a_row = 0;
		bool unread = false;
		for (uint32_t at = from; at < end && at < from + 64 && in_a_row < 3 && !unread; at++) {
			uint32_t number = 0;
			int count = 0;
			if (frame_beginning_in(at, number, &unread, &count)) {
				in_a_row = in_a_row > 0 && number == next ? in_a_row + 1 : 1;
				next = number + (uint32_t)count;
			}
		}
		if (in_a_row >= 3) {
			follow = 2;
		}
	}
	sacd_media->seek((uint64_t)sel_track_current_lsn * (uint64_t)sector_size);
	return follow >= 2;
}

bool sacd_disc_t::read_frame(uint8_t* frame_data, size_t* frame_size, frame_type_e* frame_type) {
	if (silent_due > 0) {
		silent_due--;
		*frame_type = FRAME_INVALID;
		return true;
	}
	while (sel_track_current_lsn < sel_track_start_lsn + sel_track_length_lsn) {
		if (packet_info_idx == audio_sector.header.packet_info_count) {
			// obtain the next sector data block
			buffer_offset = 0;
			packet_info_idx = 0;
			frame_info_idx = 0;
			size_t read_bytes = sacd_media->read(sector_buffer, sector_size);
			sel_track_current_lsn++;
			if (read_bytes != sector_size) {
				// Arietta: on behind it (reading stops where it fails, and stayed there to the track's end).
				sacd_media->seek((uint64_t)sel_track_current_lsn * (uint64_t)sector_size);
				if (pass_over(frame_data, frame_size, frame_type, true)) {
					return true;
				}
				continue;
			}
			memcpy(&audio_sector.header, buffer + buffer_offset, AUDIO_SECTOR_HEADER_SIZE);
			buffer_offset += AUDIO_SECTOR_HEADER_SIZE;
			for (uint8_t i = 0; i < audio_sector.header.packet_info_count; i++) {
				audio_sector.packet[i].frame_start = ((buffer + buffer_offset)[0] >> 7) & 1;
				audio_sector.packet[i].data_type = ((buffer + buffer_offset)[0] >> 3) & 7;
				audio_sector.packet[i].packet_length = ((buffer + buffer_offset)[0] & 7) << 8 | (buffer + buffer_offset)[1];
				buffer_offset += AUDIO_PACKET_INFO_SIZE;
			}
			if (audio_sector.header.dst_encoded) {
				memcpy(audio_sector.frame, buffer + buffer_offset, AUDIO_FRAME_INFO_SIZE * audio_sector.header.frame_info_count);
				buffer_offset += AUDIO_FRAME_INFO_SIZE * audio_sector.header.frame_info_count;
			}
			else {
				for (uint8_t i = 0; i < audio_sector.header.frame_info_count; i++) {
					memcpy(&audio_sector.frame[i], buffer + buffer_offset, AUDIO_FRAME_INFO_SIZE - 1);
					buffer_offset += AUDIO_FRAME_INFO_SIZE - 1;
				}
			}
			if (!is_the_areas()) {
				if (pass_over(frame_data, frame_size, frame_type, false)) {
					return true;
				}
				continue;
			}
		}
		bool makes_sense = true;
		while (packet_info_idx < audio_sector.header.packet_info_count && makes_sense) {
			audio_packet_info_t* packet = &audio_sector.packet[packet_info_idx];
			switch (packet->data_type) {
			case DATA_TYPE_AUDIO:
				if (frame.started) {
					if (packet->frame_start) {
						const size_t whole = channel_count * kPlainFrame;
						if (frame.spoilt || (frame.dst_encoded ? (size_t)frame.size > whole + 16 : (size_t)frame.size != whole)) {
							doubt(frame_lsn);   // something was among its sectors that is none of its
						}
						*frame_type = FRAME_INVALID;
						if (!frame.spoilt && (size_t)frame.size <= *frame_size) {
							memcpy(frame_data, frame.data, frame.size);
							*frame_size = frame.size;
							*frame_type = frame.dst_encoded ? FRAME_DST : FRAME_DSD;
						}
						frame.started = false;
						if (due >= 0) {
							due++;
						}
						return true;
					}
				}
				else {
					if (packet->frame_start) {
						const int64_t number = number_in_sector(frame_info_idx);
						const int64_t missing = lost ? missing_before(number) : 0;
						if (lost && missing <= 0 && sel_track_current_lsn >= sel_track_start_lsn + sel_track_length_lsn) {
							// In a track's last sector its last frame ends; what begins there is the next track's.
							lost = false;
							*frame_type = FRAME_INVALID;
							return false;
						}
						if (lost && missing >= 0) {
							lost = false;
							due = number >= 0 ? number : due >= 0 ? due + missing : -1;
						}
						else if (!lost && number >= 0) {
							if (number == (due >= 0 ? due : start_due)) {
								follow = std::min(follow + 1, 2);
							}
							else if (follow < 2) {
								follow = 0;
							}
							due = number;
						}
						if (missing > 0) {   // this packet is read when they have been given
							silent_due = (uint32_t)missing - 1;
							*frame_type = FRAME_INVALID;
							return true;
						}
						if (missing == 0) {
							frame.size = 0;
							frame.dst_encoded = audio_sector.header.dst_encoded;
							frame.started = true;
							frame.spoilt = false;
							frame_lsn = sel_track_current_lsn;
						}   // (else its time has gone by in silence)
					}
				}
				if (frame.started) {
					if (buffer_offset + packet->packet_length > SACD_LSN_SIZE) {
						makes_sense = false;
						continue;
					}
					// Arietta: too much for a frame spoils that frame, not the one that begins behind it.
					frame.spoilt = frame.spoilt || (size_t)frame.size + packet->packet_length > std::min(*frame_size, sizeof(frame.data));
					if (!frame.spoilt) {
						memcpy(frame.data + frame.size, buffer + buffer_offset, packet->packet_length);
						frame.size += packet->packet_length;
					}
				}
				if (packet->frame_start) {
					frame_info_idx++;
				}
				break;
			case DATA_TYPE_SUPPLEMENTARY:
			case DATA_TYPE_PADDING:
				break;
			default:
				break;
			}
			buffer_offset += packet->packet_length;
			packet_info_idx++;
		}
		if (!makes_sense && pass_over(frame_data, frame_size, frame_type, false)) {
			return true;
		}
	}
	if (frame.started) {
		frame.started = false;
		*frame_type = FRAME_INVALID;
		if (!frame.spoilt && (size_t)frame.size <= *frame_size) {
			memcpy(frame_data, frame.data, frame.size);
			*frame_size = frame.size;
			*frame_type = frame.dst_encoded ? FRAME_DST : FRAME_DSD;
		}
		if (due >= 0) {
			due++;
		}
		return true;
	}
	if (lost) {   // Arietta: the track ends in what could not be read: up to where the list says it ends
		lost = false;
		int64_t end = -1;
		scarletbook_area_t* area = get_area(track_area);
		if (area && area->area_tracklist_time) {
			const area_tracklist_time_t& times = *area->area_tracklist_time;
			end = sel_track_index + 1 < get_tracks(track_area) ? frames_of(times.start[sel_track_index + 1]) : frames_of(times.start[sel_track_index]) + frames_of(times.duration[sel_track_index]);
		}
		const int64_t missing = missing_before(end);
		if (missing > 0) {
			silent_due = (uint32_t)missing - 1;
			*frame_type = FRAME_INVALID;
			return true;
		}
	}
	*frame_type = FRAME_INVALID;
	return false;
}

// Arietta: frames of every SACD area (Scarlet Book: 75 a second).
static constexpr uint32_t kFramesPerSecond = 75;

bool sacd_disc_t::frame_beginning_in(uint32_t lsn, uint32_t& frame, bool* unread, int* count) {
	uint8_t data[SACD_LSN_SIZE];
	const bool came = read_blocks_raw(lsn, 1, data);
	if (unread) {
		*unread = !came;
	}
	if (!came) {
		return false;
	}
	audio_frame_header_t header;
	memcpy(&header, data, AUDIO_SECTOR_HEADER_SIZE);   // as read_frame() reads it
	if (header.frame_info_count == 0) {
		return false;
	}
	if (count) {
		*count = header.frame_info_count;
	}
	const size_t at = AUDIO_SECTOR_HEADER_SIZE + (size_t)header.packet_info_count * AUDIO_PACKET_INFO_SIZE;
	const uint8_t minutes = data[at], seconds = data[at + 1], frames = data[at + 2];
	if (seconds >= 60 || frames >= kFramesPerSecond) {
		return false;
	}
	frame = ((uint32_t)minutes * 60 + seconds) * kFramesPerSecond + frames;
	return true;
}

// Arietta: the frame that holds the time asked for. Each sector names the time of every frame that
// begins in it (minutes, seconds, frames from the start of the area; checked on real discs, plain
// and DST). The sector is guessed from the time's share of the track, the guess mended by what the
// sectors say, and the frames before the one asked for are read and passed over.
bool sacd_disc_t::seek(double seconds) {
	const double duration = get_duration();
	if (!(duration > 0.0) || !(seconds > 0.0)) {   // Arietta: also catches NaN
		seconds = 0.0;
	}
	const uint32_t index = get_track_index();
	const area_id_e area = get_track_area_id();
	const uint32_t first = sel_track_start_lsn, length = sel_track_length_lsn, end = first + length;
	// select_track() gives a track's own length; an area read as one stream keeps its own.
	const auto go = [&](uint32_t offset) {
		const bool ok = select_track(index, area, offset);
		sel_track_length_lsn = length;
		return ok;
	};
	if (seconds == 0.0) {
		return go(0);
	}
	// By position, as upstream did, where the sectors say nothing that can be used.
	const auto by_position = [&] {
		const uint64_t offset = (uint64_t)((double)length * sector_size * seconds / duration);
		return go((uint32_t)std::min<uint64_t>(offset / sector_size, length));
	};
	// The track's second 0 is its first frame: the first that begins in one of its sectors.
	uint32_t origin = 0, origin_lsn = first;
	bool unread_there = false;
	while (origin_lsn < end && origin_lsn < first + 64 && !frame_beginning_in(origin_lsn, origin, &unread_there)) {
		if (unread_there && get_area(area)->area_tracklist_time) {   // the time the disc's list gives the track
			origin = (uint32_t)frames_of(get_area(area)->area_tracklist_time->start[index]);
			origin_lsn = first;
			break;
		}
		origin_lsn++;
	}
	if (origin_lsn == end || origin_lsn == first + 64) {
		return by_position();
	}
	const uint32_t fps = get_framerate() ? get_framerate() : kFramesPerSecond;
	const uint32_t target = origin + (uint32_t)std::floor(seconds * fps);
	// lo: a sector in which a frame at or before the target begins (lo_frame);
	// hi: from here on no frame at or before it begins (or nothing can be read).
	uint32_t lo = origin_lsn, lo_frame = origin, hi = end, hi_frame = 0;
	bool hi_known = false;
	for (unsigned probes = 1; hi - lo > 8 && probes <= 64; probes++) {
		// Sectors per frame: between what is known on either side, else the track's average.
		const double per_frame = hi_known && hi_frame > lo_frame ? (double)(hi - lo) / (hi_frame - lo_frame)
		                                                         : (double)length / std::max(1.0, duration * fps);
		uint32_t probe = probes % 3 == 0 ? lo + (hi - lo) / 2   // every third time halved, so that no layout makes it crawl
		                                 : lo + (uint32_t)std::min(std::llround((target - lo_frame) * per_frame), (long long)(hi - lo));
		probe = std::clamp(probe, lo + 1, hi - 1);
		// A frame of plain DSD spans several sectors: the first from the probe on in which one begins. Over
		// sectors that cannot be read in steps that grow (a disk may take seconds over each), to the last
		// before `hi`: what lies behind them can be reached all the same.
		uint32_t at = probe, frame = 0, step = 0;
		bool found = false;
		for (uint32_t none = 0; at < hi && none < 16;) {
			bool unread = false;
			if (frame_beginning_in(at, frame, &unread)) {
				found = true;
				break;
			}
			if (!unread) {
				none++;
				at++;
				continue;
			}
			step = step ? step * 2 : 1;
			at = at + step < hi || at + 16 >= hi ? at + step : hi - 16;
		}
		if (found && frame >= lo_frame && frame <= target) {
			lo = at;
			lo_frame = frame;
		}
		else {
			hi = found && step ? at : probe;
			hi_frame = found ? frame : 0;
			hi_known = found && frame > target;
		}
	}
	// The last of the sectors left in which a frame at or before the target begins.
	uint32_t from = lo, from_frame = lo_frame;
	for (uint32_t at = lo + 1; at < hi && at <= lo + 8; at++) {
		uint32_t frame = 0;
		if (frame_beginning_in(at, frame) && frame >= from_frame && frame <= target) {
			from = at;
			from_frame = frame;
		}
	}
	if (!go(from - first)) {
		return false;
	}
	// Reading begins with the first frame that begins in that sector; those before the target are
	// passed over, a silent one for each that cannot be read. After a few of those the rest up to the
	// target count as given (reading on to them may take a bad disk minutes).
	due = from_frame;
	std::vector<uint8_t> passed(MAX_DATA_SIZE);
	int unread = 0;
	uint32_t before = from_frame;
	for (; before < target && (unread < 16 || !lost); before++) {
		size_t size = passed.size();
		frame_type_e type = FRAME_INVALID;
		if (!read_frame(passed.data(), &size, &type)) {
			break;
		}
		unread += type == FRAME_INVALID;
	}
	if (unread >= 16 && lost && before < target) {
		const uint32_t ready = std::min(silent_due, target - before);   // (counted already)
		silent_due -= ready;
		if (due >= 0) {
			due += target - before - ready;
		}
		silent_given += target - before - ready;
	}
	return true;
}

bool sacd_disc_t::read_blocks_raw(uint32_t lb_start, uint32_t block_count, uint8_t* data) {
	switch (sector_size) {
	case SACD_LSN_SIZE: 
		sacd_media->seek((uint64_t)lb_start * (uint64_t)SACD_LSN_SIZE);
		if (sacd_media->read(data, block_count * SACD_LSN_SIZE) != block_count * SACD_LSN_SIZE) {
			sector_bad_reads++;
			return false;
		}
		break;
	case SACD_PSN_SIZE: 
		for (uint32_t i = 0; i < block_count; i++) {
			sacd_media->seek((uint64_t)(lb_start + i) * (uint64_t)SACD_PSN_SIZE + 12);
			if (sacd_media->read(data + i * SACD_LSN_SIZE, SACD_LSN_SIZE) != SACD_LSN_SIZE) {
				sector_bad_reads++;
				return false;
			}
		}
		break;
	}
	return true;
}

bool sacd_disc_t::read_master_toc() {
	uint8_t*      p;
	master_toc_t* master_toc;

	sb_handle.master_data = (uint8_t*)malloc(MASTER_TOC_LEN * SACD_LSN_SIZE);
	if (!sb_handle.master_data) {
		return false;
	}

	if (!read_blocks_raw(START_OF_MASTER_TOC, MASTER_TOC_LEN, sb_handle.master_data)) {
		return false;
	}

	master_toc = sb_handle.master_toc = (master_toc_t*)sb_handle.master_data;
	if (strncmp("SACDMTOC", master_toc->id, 8) != 0) {
		return false;
	}

	SWAP16(master_toc->album_set_size);
	SWAP16(master_toc->album_sequence_number);
	SWAP32(master_toc->area_1_toc_1_start);
	SWAP32(master_toc->area_1_toc_2_start);
	SWAP16(master_toc->area_1_toc_size);
	SWAP32(master_toc->area_2_toc_1_start);
	SWAP32(master_toc->area_2_toc_2_start);
	SWAP16(master_toc->area_2_toc_size);
	SWAP16(master_toc->disc_date_year);

	if (master_toc->version.major > SUPPORTED_VERSION_MAJOR || master_toc->version.minor > SUPPORTED_VERSION_MINOR) {
		return false;
	}

	// point to eof master header
	p = sb_handle.master_data + SACD_LSN_SIZE;

	// set pointers to text content
	for (int i = 0; i < MAX_LANGUAGE_COUNT; i++) {
		master_sacd_text_t* master_text = (master_sacd_text_t*)p;

		if (strncmp("SACDText", master_text->id, 8) != 0) {
			return false;
		}

		SWAP16(master_text->album_title_position);
		SWAP16(master_text->album_artist_position);
		SWAP16(master_text->album_publisher_position);
		SWAP16(master_text->album_copyright_position);
		SWAP16(master_text->album_title_phonetic_position);
		SWAP16(master_text->album_artist_phonetic_position);
		SWAP16(master_text->album_publisher_phonetic_position);
		SWAP16(master_text->album_copyright_phonetic_position);
		SWAP16(master_text->disc_title_position);
		SWAP16(master_text->disc_artist_position);
		SWAP16(master_text->disc_publisher_position);
		SWAP16(master_text->disc_copyright_position);
		SWAP16(master_text->disc_title_phonetic_position);
		SWAP16(master_text->disc_artist_phonetic_position);
		SWAP16(master_text->disc_publisher_phonetic_position);
		SWAP16(master_text->disc_copyright_phonetic_position);

		// we only use the first SACDText entry
		if (i == 0) {
			uint8_t current_charset = sb_handle.master_toc->locales[i].character_set & 0x07;

			if (master_text->album_title_position)
				sb_handle.master_text.album_title = text_at(master_text, master_text->album_title_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_title_phonetic_position)
				sb_handle.master_text.album_title_phonetic = text_at(master_text, master_text->album_title_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_artist_position)
				sb_handle.master_text.album_artist = text_at(master_text, master_text->album_artist_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_artist_phonetic_position)
				sb_handle.master_text.album_artist_phonetic = text_at(master_text, master_text->album_artist_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_publisher_position)
				sb_handle.master_text.album_publisher = text_at(master_text, master_text->album_publisher_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_publisher_phonetic_position)
				sb_handle.master_text.album_publisher_phonetic = text_at(master_text, master_text->album_publisher_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_copyright_position)
				sb_handle.master_text.album_copyright = text_at(master_text, master_text->album_copyright_position, SACD_LSN_SIZE, current_charset);
			if (master_text->album_copyright_phonetic_position)
				sb_handle.master_text.album_copyright_phonetic = text_at(master_text, master_text->album_copyright_phonetic_position, SACD_LSN_SIZE, current_charset);

			if (master_text->disc_title_position)
				sb_handle.master_text.disc_title = text_at(master_text, master_text->disc_title_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_title_phonetic_position)
				sb_handle.master_text.disc_title_phonetic = text_at(master_text, master_text->disc_title_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_artist_position)
				sb_handle.master_text.disc_artist = text_at(master_text, master_text->disc_artist_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_artist_phonetic_position)
				sb_handle.master_text.disc_artist_phonetic = text_at(master_text, master_text->disc_artist_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_publisher_position)
				sb_handle.master_text.disc_publisher = text_at(master_text, master_text->disc_publisher_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_publisher_phonetic_position)
				sb_handle.master_text.disc_publisher_phonetic = text_at(master_text, master_text->disc_publisher_phonetic_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_copyright_position)
				sb_handle.master_text.disc_copyright = text_at(master_text, master_text->disc_copyright_position, SACD_LSN_SIZE, current_charset);
			if (master_text->disc_copyright_phonetic_position)
				sb_handle.master_text.disc_copyright_phonetic = text_at(master_text, master_text->disc_copyright_phonetic_position, SACD_LSN_SIZE, current_charset);
		}
		p += SACD_LSN_SIZE;
	}

	sb_handle.master_man = (master_man_t*)p;
	if (strncmp("SACD_Man", sb_handle.master_man->id, 8) != 0) {
		return false;
	}
	return true;
}

bool sacd_disc_t::read_area_toc(int area_idx) {
	area_toc_t*         area_toc;
	uint8_t*            area_data;
	uint8_t*            p;
	int                 sacd_text_idx = 0;
	scarletbook_area_t* area = &sb_handle.area[area_idx];
	uint8_t             current_charset;

	// Arietta: open() uses a slot again when the area read into it before was refused. Nothing of
	// that area may stay: its track lists and texts point into the data that was freed for this one,
	// and an area must be judged by its own table alone. Only the data just read is kept.
	{
		uint8_t* const data = area->area_data;
		const size_t data_size = area->area_data_size;
		*area = scarletbook_area_t{};
		area->area_data = data;
		area->area_data_size = data_size;
	}

	p = area_data = area->area_data;
	area_toc = area->area_toc = (area_toc_t*)area_data;

	if (strncmp("TWOCHTOC", area_toc->id, 8) != 0 && strncmp("MULCHTOC", area_toc->id, 8) != 0) {
		return false;
	}

	SWAP16(area_toc->size);
	SWAP32(area_toc->track_start);
	SWAP32(area_toc->track_end);
	SWAP16(area_toc->area_description_offset);
	SWAP16(area_toc->copyright_offset);
	SWAP16(area_toc->area_description_phonetic_offset);
	SWAP16(area_toc->copyright_phonetic_offset);
	SWAP32(area_toc->max_byte_rate);
	SWAP16(area_toc->track_text_offset);
	SWAP16(area_toc->index_list_offset);
	SWAP16(area_toc->access_list_offset);

	current_charset = area->area_toc->languages[sacd_text_idx].character_set & 0x07;

	if (area_toc->copyright_offset)
		area->copyright = text_at(area_toc, area_toc->copyright_offset, area->area_data_size, current_charset);
	if (area_toc->copyright_phonetic_offset)
		area->copyright_phonetic = text_at(area_toc, area_toc->copyright_phonetic_offset, area->area_data_size, current_charset);
	if (area_toc->area_description_offset)
		area->description = text_at(area_toc, area_toc->area_description_offset, area->area_data_size, current_charset);
	if (area_toc->area_description_phonetic_offset)
		area->description_phonetic = text_at(area_toc, area_toc->area_description_phonetic_offset, area->area_data_size, current_charset);

	if (area_toc->version.major > SUPPORTED_VERSION_MAJOR || area_toc->version.minor > SUPPORTED_VERSION_MINOR) {
		return false;
	}
	
	// is this the 2 channel?
	if (area_toc->channel_count == 2 && area_toc->loudspeaker_config == 0) {
		sb_handle.twoch_area_idx = area_idx;
	}
	else {
		sb_handle.mulch_area_idx = area_idx;
	}

	// Area TOC size is SACD_LSN_SIZE
	p += SACD_LSN_SIZE;

	// Arietta: never walk past what was read for this area, whatever the TOC says about its own size.
	const size_t toc_bytes = (size_t)area_toc->size * SACD_LSN_SIZE < area->area_data_size ? (size_t)area_toc->size * SACD_LSN_SIZE : area->area_data_size;
	const char* const area_end = (const char*)area_data + toc_bytes;
	#define ARIETTA_BLOCK_FITS(sectors) ((const char*)p + (size_t)(sectors) * SACD_LSN_SIZE <= area_end)

	while (p < (area_data + toc_bytes)) {
		if (strncmp((char*)p, "SACDTTxt", 8) == 0) {
			// we discard all other SACDTTxt entries
			if (sacd_text_idx == 0 && ARIETTA_BLOCK_FITS(1)) {
				for (uint8_t i = 0; i < area_toc->track_count; i++) {
					area_text_t* area_text;
					uint8_t      track_type, track_amount;
					char*        track_ptr;
					area_text = area->area_text = (area_text_t*)p;
					SWAP16(area_text->track_text_position[i]);
					if (area_text->track_text_position[i] > 0) {
						track_ptr = (char*)(p + area_text->track_text_position[i]);
						if (track_ptr + 4 >= area_end) {
							continue;
						}
						track_amount = *track_ptr;
						track_ptr += 4;
						for (uint8_t j = 0; j < track_amount; j++) {
							if (track_ptr + 2 >= area_end) {
								break;
							}
							track_type = *track_ptr;
							track_ptr++;
							track_ptr++;                         // skip unknown 0x20
							if (*track_ptr != 0) {
								switch (track_type) {
								case TRACK_TYPE_TITLE:
									area->area_track_text[i].track_type_title = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_PERFORMER:
									area->area_track_text[i].track_type_performer = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_SONGWRITER:
									area->area_track_text[i].track_type_songwriter = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_COMPOSER:
									area->area_track_text[i].track_type_composer = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_ARRANGER:
									area->area_track_text[i].track_type_arranger = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_MESSAGE:
									area->area_track_text[i].track_type_message = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_EXTRA_MESSAGE:
									area->area_track_text[i].track_type_extra_message = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_TITLE_PHONETIC:
									area->area_track_text[i].track_type_title_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_PERFORMER_PHONETIC:
									area->area_track_text[i].track_type_performer_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_SONGWRITER_PHONETIC:
									area->area_track_text[i].track_type_songwriter_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_COMPOSER_PHONETIC:
									area->area_track_text[i].track_type_composer_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_ARRANGER_PHONETIC:
									area->area_track_text[i].track_type_arranger_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_MESSAGE_PHONETIC:
									area->area_track_text[i].track_type_message_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								case TRACK_TYPE_EXTRA_MESSAGE_PHONETIC:
									area->area_track_text[i].track_type_extra_message_phonetic = text_at(track_ptr, 0, (size_t)(area_end - track_ptr), current_charset);
									break;
								}
							}
							if (j < track_amount - 1) {
								while (track_ptr < area_end && *track_ptr != 0) {
									track_ptr++;
								}
								while (track_ptr < area_end && *track_ptr == 0) {
									track_ptr++;
								}
							}
						}
					}
				}
			}
			sacd_text_idx++;
			p += SACD_LSN_SIZE;
		}
		else if (strncmp((char*)p, "SACD_IGL", 8) == 0) {
			if (ARIETTA_BLOCK_FITS(2)) {
				area->area_isrc_genre = (area_isrc_genre_t*)p;
			}
			p += SACD_LSN_SIZE * 2;
		}
		else if (strncmp((char*)p, "SACD_ACC", 8) == 0) {
			// skip
			p += SACD_LSN_SIZE * 32;
		}
		else if (strncmp((char*)p, "SACDTRL1", 8) == 0) {
			if (!ARIETTA_BLOCK_FITS(1)) {
				break;
			}
			area_tracklist_offset_t* tracklist;
			tracklist = area->area_tracklist_offset = (area_tracklist_offset_t*)p;
			for (uint8_t i = 0; i < area_toc->track_count; i++) {
				SWAP32(tracklist->track_start_lsn[i]);
				SWAP32(tracklist->track_length_lsn[i]);
			}
			p += SACD_LSN_SIZE;
		}
		else if (strncmp((char*)p, "SACDTRL2", 8) == 0) {
			if (!ARIETTA_BLOCK_FITS(1)) {
				break;
			}
			area->area_tracklist_time = (area_tracklist_time_t*)p;
			p += SACD_LSN_SIZE;
		}
		else {
			break;
		}
	}
	#undef ARIETTA_BLOCK_FITS
	// Arietta: an area is only usable with both track lists.
	if (!area->area_tracklist_offset || !area->area_tracklist_time) {
		if (sb_handle.twoch_area_idx == area_idx) {
			sb_handle.twoch_area_idx = -1;
		}
		if (sb_handle.mulch_area_idx == area_idx) {
			sb_handle.mulch_area_idx = -1;
		}
		return false;
	}
	return true;
}

void sacd_disc_t::free_area(scarletbook_area_t* area) {
	for (uint8_t i = 0; i < area->area_toc->track_count; i++) {
	}
}
