/*
* MPD SACD Decoder plugin
* Copyright (c) 2017 Maxim V.Anisiutkin <maxim.anisiutkin@gmail.com>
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

#ifndef _SACD_DISC_H_INCLUDED
#define _SACD_DISC_H_INCLUDED

#include "config.h"

#include <cstdint>

#include "endianess.h"
#include "scarletbook.h"
#include "sacd_reader.h"

#define CP_ACP 0

#define SACD_PSN_SIZE 2064
#define MAX_DATA_SIZE (1024 * 64)

typedef struct {
	uint8_t data[MAX_DATA_SIZE];
	int     size;
	bool    started;
	int     sector_count;
	int     dst_encoded;
	bool    spoilt;   // Arietta: more came for it than a frame holds
} audio_frame_t;

class sacd_disc_t : public sacd_reader_t {
private:
	sacd_media_t*        sacd_media;
	open_mode_e          mode;
	scarletbook_handle_t sb_handle;
	area_id_e            track_area;
	uint32_t             sel_track_index;
	uint32_t             sel_track_start_lsn;
	uint32_t             sel_track_length_lsn;
	uint32_t             sel_track_current_lsn;
	uint32_t             channel_count;
	bool                 is_emaster;
	bool                 is_dst_encoded;
	audio_sector_t       audio_sector;
	audio_frame_t        frame;
	int                  packet_info_idx;
	uint8_t              sector_buffer[SACD_PSN_SIZE];
	uint32_t             sector_size;
	int                  sector_bad_reads;
	uint8_t*             buffer;
	int                  buffer_offset;
public:
	sacd_disc_t();
	~sacd_disc_t();
	scarletbook_area_t* get_area(area_id_e area_id);
	uint32_t get_tracks() override;
	uint32_t get_tracks(area_id_e area_id = AREA_BOTH) override;
	area_id_e get_track_area_id();
	uint32_t get_track_index();
	uint32_t get_channels() override;
	uint32_t get_loudspeaker_config() override;
	uint32_t get_samplerate() override;
	uint16_t get_framerate() override;
	uint64_t get_size() override;
	uint64_t get_offset() override;
	double get_duration() override;
	double get_duration(uint32_t track_index) override;
	void get_info(uint32_t track_index, TagHandler& handler) override;
	uint32_t get_track_length_lsn();
	bool is_dst() override;
	void set_emaster(bool emaster) override;
	bool open(sacd_media_t* sacd_media, open_mode_e mode = MODE_MULTI_TRACK) override;
	bool close() override;
	void select_area(area_id_e area_id) override;
	bool select_track(uint32_t track_index, area_id_e area_id = AREA_BOTH, uint32_t offset = 0) override;
	// Arietta: read an area as one stream, from the start of its first track to its end.
	bool select_whole_area(area_id_e area_id);
	bool read_frame(uint8_t* frame_data, size_t* frame_size, frame_type_e* frame_type) override;
	// Arietta: to the frame that holds the time asked for, found by the time codes of the sectors
	// (upstream went by the position in the track, which is approximate wherever frames differ in
	// size, as DST frames do). The time is counted from the first frame of the track.
	bool seek(double seconds) override;
	bool read_blocks_raw(uint32_t lb_start, uint32_t block_count, uint8_t* data);
	// Arietta: public, so that the texts of the disc can be read as they are (see sacd_text.h).
	scarletbook_handle_t* get_handle();
private:
	// Arietta: after a place that cannot be read (or makes no sense) as many silent frames are given as
	// lie there, so that what follows comes at its own time: each sector says the time of every frame
	// that begins in it. read_frame() hands them out as invalid ones.
	// The frames of an area are numbered by their time codes, one after the other.
	int64_t  due;              // the number of the frame to be given next (-1: not known)
	int64_t  start_due;        // of the track's first, by the disc's list (-1: not reading from there)
	int      follow;           // frames so far whose number was the one due, 2 at most: this disc's can be gone by
	bool     looked_ahead;     // whether they can was looked for in the sectors ahead
	bool     made_otherwise;   // its sectors are not put together as the standard says, and are its all the same
	int      turned_away;      // sectors in a row that look like the area's and were taken for none of its, by their numbers
	int      frame_info_idx;   // frames that began in this sector so far
	uint32_t frame_lsn;        // behind the sector in which the frame being put together began
	bool     lost;             // something is missing, or may be: the next frame that begins says how much
	uint32_t lost_lsn;         // where that began
	uint32_t lost_sectors;     // how many sectors gave nothing since
	uint32_t lost_begun;       // 1 where a frame had begun before them, which is lost too
	uint32_t silent_given;     // silent frames given for them so far
	uint32_t silent_due;       // silent frames to be given before anything else
	double frames_per_sector();
	bool lose_sector(bool unread);   // true where a silent frame is to be given for it now
	bool pass_over(uint8_t* frame_data, size_t* frame_size, frame_type_e* frame_type, bool unread);
	void doubt(uint32_t since_lsn);
	bool may_be(int64_t number);
	int64_t missing_before(int64_t number);
	int64_t number_in_sector(int idx);
	bool is_the_areas();
	bool goes_on(int64_t number);
	bool numbers_follow();
	// Arietta: the time code (frames from the start of the area) of the first frame that begins in
	// the sector at `lsn`, and how many begin there; false where none begins there or the sector cannot
	// be read (`unread`).
	bool frame_beginning_in(uint32_t lsn, uint32_t& frame, bool* unread = nullptr, int* count = nullptr);
	bool read_master_toc();
	bool read_area_toc(int area_idx);
	void free_area(scarletbook_area_t* area);
};

#endif
