// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/sacd_source.h"

#include "engine/sacd_text.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

#include "engine/dst_decoder.h"
#include "sacd_disc.h"
#include "sacd_dsdiff.h"
#include "sacd_media.h"
#include "tag/Handler.hxx"

namespace arietta {

namespace {

area_id_e to_area(TrackRef::Area a) { return a == TrackRef::Area::Multichannel ? AREA_MULCH : AREA_TWOCH; }

struct InfoCollector final : TagHandler {
	TrackInfo& out;
	explicit InfoCollector(TrackInfo& o) : out(o) {}
	void OnTag(TagType type, std::string_view v) override {
		std::string s(v);
		switch (type) {
		case TAG_TITLE: out.title = s; break;
		case TAG_ARTIST: if (out.artist.empty()) out.artist = s; break;
		case TAG_PERFORMER: if (out.artist.empty()) out.artist = s; break;
		case TAG_ALBUM: out.album = s; break;
		case TAG_DATE: out.date = s; break;
		case TAG_GENRE: out.genre = s; break;
		default: break;
		}
	}
};

std::unique_ptr<sacd_reader_t> make_reader(SacdSource::Kind k) {
	if (k == SacdSource::Kind::Iso) return std::make_unique<sacd_disc_t>();
	return std::make_unique<sacd_dsdiff_t>();
}

}  // namespace

SacdSource::SacdSource(const TrackRef& ref, Kind kind) : kind_(kind) {
	media_ = std::make_unique<sacd_media_file_t>();
	if (!media_->open(ref.path.c_str())) throw SourceError("cannot open " + ref.path);
	reader_ = make_reader(kind);
	// ISO: per-track access. DSDIFF: the whole file is one track (edited-master markers ignored).
	const open_mode_e mode = kind == Kind::Iso ? MODE_MULTI_TRACK : MODE_SINGLE_TRACK;
	if (!reader_->open(media_.get(), mode))
		throw SourceError(std::string(kind == Kind::Iso ? "not a readable SACD image: " : "not a readable DSDIFF file: ") + ref.path);

	uint32_t track = ref.subtrack < 0 ? 0 : (uint32_t)ref.subtrack;
	if (kind == Kind::Iso) {
		area_id_e area = to_area(ref.area);
		if (reader_->get_tracks(area) == 0) area = area == AREA_TWOCH ? AREA_MULCH : AREA_TWOCH;  // disc lacks that area
		if (track >= reader_->get_tracks(area)) throw SourceError("no such track on the disc: " + ref.label());
		reader_->select_area(area);
		if (!reader_->select_track(track, area)) throw SourceError("cannot select track " + ref.label());
		duration_ = reader_->get_duration(track);
		// Some image files are shorter than the disc they describe: the end of the last area is not in
		// the file (seen on rips that also carry extra sectors in front). Such a track plays as far as
		// the file goes; a track that lies entirely behind the end of the file cannot be played.
		media_bytes_ = (uint64_t)std::max<int64_t>(media_->get_size(), 0);
		const uint64_t begin = reader_->get_offset(), bytes = reader_->get_size();
		if (begin >= media_bytes_) throw SourceError("the image file is cut short and ends before this track: " + ref.label());
		if (begin + bytes > media_bytes_ && bytes > 0) {
			cut_short_ = true;
			missing_frames_ = (uint64_t)std::llround((double)(begin + bytes - media_bytes_) / (double)bytes * duration_ * 75.0);
		}
	} else {
		reader_->select_area(AREA_BOTH);
		if (!reader_->select_track(0, AREA_BOTH)) throw SourceError("cannot read DSDIFF track: " + ref.path);
		duration_ = reader_->get_duration(0);
	}
	if (kind == Kind::Iso) {
		// The disc's texts as they are written on it; the reader's own get_info() works the area and
		// the track number into titles.
		const SacdDiscText disc = sacd_text_of(static_cast<sacd_disc_t&>(*reader_), false);
		const SacdAreaText* area = disc.find(static_cast<sacd_disc_t&>(*reader_).get_track_area_id() == AREA_MULCH ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo);
		info_.album = disc.title();
		info_.artist = disc.artist();
		info_.date = disc.date;
		info_.genre = disc.genre;
		if (area && track < area->tracks.size()) {
			const SacdTrackText& text = area->tracks[track];
			info_.title = text.title;
			if (!text.performer.empty()) info_.artist = text.performer;
			if (!text.genre.empty()) info_.genre = text.genre;
		}
	} else {
		InfoCollector collect(info_);
		reader_->get_info(track, collect);
	}
	if (info_.title.empty()) info_.title = std::filesystem::path(ref.path).stem().generic_string();
	info_.track_number = track + 1;

	format_.kind = SampleKind::DSD;
	format_.rate = reader_->get_samplerate();
	format_.channels = reader_->get_channels();
	format_.bits = 1;
	{
		// Loudspeaker configuration as the disc (or the DSDIFF file) declares it: 0 is two-channel
		// stereo, 3 five channels after ITU-R BS.775 (the surrounds stand at the sides), 4 the same
		// with a channel for low frequencies. Anything else: the usual meaning of the count.
		using C = Channel;
		const uint32_t speakers = reader_->get_loudspeaker_config();
		if (format_.channels == 2 && speakers == 0) format_.layout = {C::FL, C::FR};
		else if (format_.channels == 5 && speakers == 3) format_.layout = {C::FL, C::FR, C::FC, C::SL, C::SR};
		else if (format_.channels == 6 && speakers == 4) format_.layout = {C::FL, C::FR, C::FC, C::LFE, C::SL, C::SR};
	}
	const uint32_t fps = reader_->get_framerate() ? reader_->get_framerate() : 75;
	// The rates size every frame before a byte of audio is read, and a file can say anything: only
	// DSD's rates (64 to 1024 times 44.1 or 48 kHz) and its 75 frames a second are taken.
	const auto a_dsd_rate = [](uint32_t rate) {
		for (const uint32_t base : {2822400u, 3072000u})
			for (uint32_t times = 1; times <= 16; times *= 2)
				if (rate == base * times) return true;
		return false;
	};
	if (!a_dsd_rate(format_.rate) || fps != 75 || format_.channels == 0 || format_.channels > 6)
		throw SourceError("unsupported SACD stream parameters in " + ref.path);
	frame_bytes_ = (size_t)format_.rate / 8 / fps * format_.channels;
	is_dst_ = reader_->is_dst();
	// The time codes of a damaged disc image may claim more than the track holds. Stop a little after the
	// listed length, so that a damaged track cannot run on for minutes.
	if (kind == Kind::Iso && duration_ > 0) frame_limit_ = (uint64_t)std::llround(duration_ * fps) + 2 * fps;
}

SacdSource::~SacdSource() {
	dst_.reset();     // join the DST worker threads before the reader goes away
	if (reader_) reader_->close();
}

std::string SacdSource::codec() const {
	const char* base = kind_ == Kind::Iso ? "SACD ISO" : "DSDIFF";
	return std::string(base) + (is_dst_ ? " (DST)" : " (DSD)");
}

// Produce the next DSD frame into pending_. False when the track is finished.
bool SacdSource::next_frame() {
	// A DST frame that did not compress is stored raw behind a one-byte header, so it can be a little
	// larger than a DSD frame.
	const size_t max_frame = is_dst_ ? frame_bytes_ + 16 : frame_bytes_;
	for (;;) {
		// Read ahead while the DST workers have room, so they decode in parallel. Without DST this
		// loop reads one frame and returns it.
		while (!input_done_ && (!dst_ || dst_->pending() < dst_->depth())) {
			if (frame_limit_ && frames_read_ >= frame_limit_) {
				input_done_ = true;
				break;
			}
			frame_.resize(max_frame);
			size_t size = max_frame;
			frame_type_e type = FRAME_INVALID;
			if (!reader_->read_frame(frame_.data(), &size, &type)) {
				input_done_ = true;
				// A DSDIFF file is read in one go, and this place cannot be passed over: no end of the file.
				broken_off_ = kind_ == Kind::Dsdiff && media_->failed();
				break;
			}
			frame_.resize(size);
			// The sector that could not be read lies behind the end of the file: the track ends here.
			if (cut_short_ && type == FRAME_INVALID && reader_->get_offset() > media_bytes_) {
				input_done_ = true;
				break;
			}
			++frames_read_;
			// A sector that claims DST inside an area declared as plain DSD is damaged data, not audio.
			if (type == FRAME_DST && !is_dst_) type = FRAME_INVALID;
			// A plain DSD frame on a disc always has the full size. A shorter one lost part of its data
			// to a damaged sector; playing it would shift everything after it (and with an odd number
			// of bytes swap the channels).
			if (type == FRAME_DSD && kind_ == Kind::Iso && frame_.size() != frame_bytes_) type = FRAME_INVALID;
			if (type == FRAME_DST) {
				if (!dst_) dst_ = std::make_unique<DstDecoder>(format_.channels, (unsigned)(frame_bytes_ / format_.channels));
				uint32_t crc = 0;
				const bool has_crc = reader_->get_frame_crc(crc);   // a DSDIFF file's checksum of the frame, if it has one
				dst_->push(std::move(frame_), has_crc ? std::optional<uint32_t>(crc) : std::nullopt);
				frame_ = {};
				continue;
			}
			if (type == FRAME_INVALID) {
				frame_.assign(frame_bytes_, 0x69);   // unreadable data: play silence
				++unreadable_;
			}
			if (dst_) {
				dst_->push_decoded(std::move(frame_));   // keep its place behind the frames being decoded
				frame_ = {};
				continue;
			}
			pending_.swap(frame_);
			pending_pos_ = 0;
			return true;
		}
		if (dst_ && dst_->pop(pending_)) {
			pending_pos_ = 0;
			return true;
		}
		if (input_done_) return false;
	}
}

size_t SacdSource::read(uint8_t* dst, size_t max_bytes) {
	max_bytes -= max_bytes % format_.channels;
	size_t out = 0;
	while (out < max_bytes) {
		if (pending_pos_ >= pending_.size()) {
			if (!next_frame()) {
				if (out == 0 && broken_off_) throw SourceError("the file could not be read on");
				break;
			}
			if (drop_) {
				pending_pos_ = std::min(drop_, pending_.size());
				drop_ = 0;
				continue;
			}
		}
		size_t n = std::min(pending_.size() - pending_pos_, max_bytes - out);
		std::memcpy(dst + out, pending_.data() + pending_pos_, n);
		pending_pos_ += n;
		out += n;
	}
	return out;
}

bool SacdSource::seek(double seconds) {
	if (!(seconds > 0)) seconds = 0;
	if (!reader_->seek(seconds)) return false;
	if (dst_) dst_->clear();   // drop frames from the old position that are still queued
	pending_.clear();
	pending_pos_ = 0;
	drop_ = 0;
	input_done_ = broken_off_ = false;
	if (kind_ == Kind::Iso) {
		// A disc image is read from the frame that holds the time (found by the sectors' time
		// codes), so the place is exact to the byte: what of that frame lies before it is dropped.
		const double fps = reader_->get_framerate() ? reader_->get_framerate() : 75;
		const double frames = std::floor(seconds * fps);
		const size_t per_channel = frame_bytes_ / format_.channels;
		drop_ = std::min((size_t)((seconds * fps - frames) * (double)per_channel), per_channel - 1) * format_.channels;
		frames_read_ = (uint64_t)frames;
	} else if (frame_limit_ && duration_ > 0) {
		const double at = std::clamp(seconds, 0.0, duration_);
		frames_read_ = (uint64_t)(at / duration_ * (double)(frame_limit_) + 1e-6);
	}
	return true;
}

uint64_t SacdSource::damaged_frames() const {
	return unreadable_ + missing_frames_ + (dst_ ? dst_->damaged_frames() : 0);
}

// (A disc image goes on behind such a place, in silence; a DSDIFF file ends there, and read() throws.)
std::string SacdSource::not_read() const {
	return media_->failures() > 0 ? "the disc image could not be read in places" : "";
}

unsigned SacdSource::iso_track_count(const std::string& path, TrackRef::Area area) {
	sacd_media_file_t media;
	if (!media.open(path.c_str())) return 0;
	sacd_disc_t disc;
	if (!disc.open(&media, MODE_MULTI_TRACK)) return 0;
	unsigned n = disc.get_tracks(to_area(area));
	disc.close();
	return n;
}

}  // namespace arietta
