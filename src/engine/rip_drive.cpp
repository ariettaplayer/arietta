// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/rip_drive.h"

#include <cdio/cdio.h>
#include <cdio/cdtext.h>
#include <cdio/logging.h>
#include <cdio/memory.h>
#include <cdio/mmc.h>
#include <cdio/mmc_ll_cmds.h>
#include <cdio/version.h>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace arietta {

namespace {

void quiet(cdio_log_level_t level, const char* message) {
	if (level >= CDIO_LOG_ERROR && message) std::fprintf(stderr, "arietta: libcdio: %s\n", message);
}

bool is_image(const std::string& device) {
	return device.size() > 4 && (device.compare(device.size() - 4, 4, ".cue") == 0 || device.compare(device.size() - 4, 4, ".CUE") == 0);
}

std::string trimmed(const char* s) {
	std::string out = s ? s : "";
	while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
	size_t start = 0;
	while (start < out.size() && out[start] == ' ') ++start;
	return out.substr(start);
}

CdText texts_of(cdtext_t* text, int track) {
	auto field = [&](cdtext_field_t f) {
		const char* s = cdtext_get_const(text, f, (track_t)track);
		return trimmed(s);
	};
	CdText t;
	t.title = field(CDTEXT_FIELD_TITLE);
	t.performer = field(CDTEXT_FIELD_PERFORMER);
	t.songwriter = field(CDTEXT_FIELD_SONGWRITER);
	t.composer = field(CDTEXT_FIELD_COMPOSER);
	t.arranger = field(CDTEXT_FIELD_ARRANGER);
	t.genre = field(CDTEXT_FIELD_GENRE);
	t.message = field(CDTEXT_FIELD_MESSAGE);
	return t;
}

class CdioRipDrive final : public RipDrive {
public:
	CdioRipDrive(CdIo_t* cd, std::string device, bool image) : cd_(cd), device_(std::move(device)), image_(image) {}
	~CdioRipDrive() override { cdio_destroy(cd_); }

	bool load(std::string* why) {
		if (!image_ && toc_by_command()) return loaded(why);
		const track_t first = cdio_get_first_track_num(cd_), count = cdio_get_num_tracks(cd_);
		if (first == CDIO_INVALID_TRACK || count == CDIO_INVALID_TRACK || count == 0) {
			if (why) *why = "the disc's table of contents could not be read";
			return false;
		}
		for (track_t t = first; t < first + count; ++t) {
			const lsn_t start = cdio_get_track_lsn(cd_, t);
			if (start == CDIO_INVALID_LSN) {
				if (why) *why = "the disc's table of contents could not be read";
				return false;
			}
			toc_.tracks.push_back({(int)t, (int32_t)start, cdio_get_track_format(cd_, t) == TRACK_FORMAT_AUDIO,
			                       cdio_get_track_preemphasis(cd_, t) == CDIO_TRACK_FLAG_TRUE});
		}
		const lsn_t leadout = cdio_get_track_lsn(cd_, CDIO_CDROM_LEADOUT_TRACK);
		if (leadout == CDIO_INVALID_LSN) {
			if (why) *why = "the disc's table of contents could not be read";
			return false;
		}
		toc_.leadout = (int32_t)leadout;
		return loaded(why);
	}

	// Whether the drive did what a command asked. libcdio's Windows driver up to 2.4.0 (MSYS2's)
	// says a command succeeded whenever Windows passed it on, also where the drive refused it
	// ("medium error", "illegal request"), and then hands over its buffer as it was: memory never
	// written, as audio that was read (Wine's own passing on gave zeros there, a sector past the
	// end of the disc "read" as silence). The drive's answer is kept all the same, in the sense
	// bytes, so they are looked at after every command: anything but "no error" or "recovered"
	// is a failure.
	bool done(driver_return_code_t rc) {
		last_ = rc;
		return rc == DRIVER_OP_SUCCESS && !refused();
	}
	bool refused() const {
		cdio_mmc_request_sense_t* sense = nullptr;
		const int length = mmc_last_cmd_sense(cd_, &sense);
		bool ok = true;
		if (length >= 3 && sense) {
			const uint8_t* b = reinterpret_cast<const uint8_t*>(sense);
			const int key = (b[0] & 0x7f) >= 0x72 ? b[1] & 0x0f : b[2] & 0x0f;   // descriptor or fixed form
			ok = key == CDIO_MMC_SENSE_KEY_NO_SENSE || key == CDIO_MMC_SENSE_KEY_RECOVERED_ERROR;
		}
		if (sense) cdio_free(sense);
		return !ok;
	}

	// The table of contents by the drive's own command (READ TOC), as the audio is read: libcdio's
	// way goes through each system's calls, and one that answers with nonsense is believed there
	// (Wine's answered with tracks 0 to 160, and libcdio wrote past the end of its table). False
	// where the drive takes no such command or what it says cannot be a disc's table: libcdio's
	// way is then tried.
	bool toc_by_command() {
		uint8_t buf[4 + 100 * 8] = {};
		mmc_cdb_t cdb{};
		CDIO_MMC_SET_COMMAND(cdb.field, CDIO_MMC_GPCMD_READ_TOC);
		cdb.field[1] = 0;            // addresses as LBA (sector 0 is where track 1 normally begins)
		cdb.field[2] = 0;            // format 0: the tracks and the lead-out
		cdb.field[6] = 0;            // from the first track
		cdb.field[7] = (uint8_t)(sizeof buf >> 8);
		cdb.field[8] = (uint8_t)(sizeof buf & 0xff);
		if (!done(mmc_run_cmd(cd_, 10000, &cdb, SCSI_MMC_DATA_READ, sizeof buf, buf))) return false;
		const size_t length = std::min(sizeof buf, (size_t)(((size_t)buf[0] << 8 | buf[1]) + 2));
		const int first = buf[2], last = buf[3];
		if (first < 1 || last > 99 || first > last || length < 4 + (size_t)(last - first + 2) * 8) return false;
		CdToc toc;
		for (int i = 0; i <= last - first + 1; ++i) {
			const uint8_t* d = buf + 4 + i * 8;
			const int control = d[1] & 0x0f, number = d[2];
			const int32_t lba = (int32_t)((uint32_t)d[4] << 24 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7]);
			const bool leadout = i == last - first + 1;
			if (leadout ? number != 0xAA : number != first + i) return false;
			// On the disc (under 100 minutes), and each further on than the one before.
			if (lba < -150 || lba > 450000 || (i > 0 && lba <= toc.tracks.back().start)) return false;
			if (leadout) toc.leadout = lba;
			else toc.tracks.push_back({number, lba, (control & 0x04) == 0, (control & 0x01) != 0});
		}
		toc_ = std::move(toc);
		return true;
	}

	bool loaded(std::string* why) {
		if (cd_audio_tracks(toc_).empty()) {
			if (why) *why = "the disc holds no music";
			return false;
		}
		if (!image_) {
			find_way();
			cdio_hwinfo_t hw{};
			if (mmc_get_hwinfo(cd_, &hw)) identity_ = {trimmed(hw.psz_vendor), trimmed(hw.psz_model), trimmed(hw.psz_revision)};
		} else identity_ = {"", "a disc image", ""};
		return true;
	}

	DriveIdentity identity() const override { return identity_; }
	const CdToc& toc() const override { return toc_; }
	std::string device() const override { return device_; }

	Speeds speeds() override {
		if (image_ || plain_) return {};
		uint8_t buf[64] = {};
		if (!done(mmc_mode_sense_10(cd_, buf, sizeof buf, CDIO_MMC_CAPABILITIES_PAGE))) return {};
		// The header (eight bytes, then block descriptors of the length it gives), then the page.
		const size_t at = 8 + ((size_t)buf[6] << 8 | buf[7]);
		if (at + 16 > sizeof buf || (buf[at] & 0x3f) != CDIO_MMC_CAPABILITIES_PAGE) return {};
		const uint8_t* page = buf + at;
		return {page[14] << 8 | page[15], page[8] << 8 | page[9]};
	}

	std::string reached() const override {
		if (image_) return {};
		std::string out = "libcdio " + std::string(cdio_version_string ? cdio_version_string : CDIO_VERSION);
		if (const char* name = cdio_get_driver_name(cd_)) out += ", its " + std::string(name) + " driver";
		if (const char* mode = cdio_get_arg(cd_, "access-mode"); mode && *mode) out += " (access mode " + std::string(mode) + ")";
		if (plain_)
			out += "; plain reads only: the drive took no commands from Arietta, so no error pointers and no sub-channel"
#ifdef _WIN32
			       " (Arietta started as administrator may send them)"
#endif
			    ;
		return out;
	}

	bool read_audio(int32_t lsn, int count, uint8_t* audio, uint8_t* c2, uint8_t* q, std::string* why) override {
		if (count <= 0) return true;
		if (image_) {
			// An image has the program and nothing around it.
			if (lsn < 0 || lsn + count > toc_.leadout || c2 || q) {
				if (why) *why = "an image holds nothing there";
				return false;
			}
			// (Sectors that cannot be read, for tests: cd_drive.h.)
			int from = 0, to = -1;
			const char* bad = std::getenv("ARIETTA_CD_BAD_SECTORS");
			if (bad) std::sscanf(bad, "%d-%d", &from, &to);
			const bool ok = !(lsn <= to && lsn + count > from) && cdio_read_audio_sectors(cd_, audio, lsn, (uint32_t)count) == DRIVER_OP_SUCCESS;
			if (!ok && why) *why = "the image could not be read there";
			return ok;
		}
		if (plain_) {
			// What the system lets through without commands: the audio and nothing with it.
			const bool ok = !c2 && !q && cdio_read_audio_sectors(cd_, audio, lsn, (uint32_t)count) == DRIVER_OP_SUCCESS;
			if (!ok && why) *why = c2 || q ? "the drive takes no commands here" : "the drive could not read there";
			return ok;
		}
		if (way_.by != ReadWay::By::ReadCd) {
			// The ways of drives that do not take READ CD: audio alone.
			const bool ok = !c2 && !q && (way_.by == ReadWay::By::System ? read_as_music(lsn, count, audio) : read_cdda(lsn, count, audio));
			if (!ok && why) *why = c2 || q ? "nothing comes with the audio that way" : "the drive could not read there";
			return ok;
		}
		if (!c2 && !q) {
			const bool ok = done(mmc_read_cd(cd_, audio, lsn, CDIO_MMC_READ_TYPE_CDDA, false, false, 0, true, false, 0, 0, kCdSectorBytes, (uint32_t)count));
			if (!ok && why) *why = "the drive could not read there";
			return ok;
		}
		// Each sector comes as its audio, then its pointers, then its Q (16 bytes, of which the
		// first 12 are the Q and its check).
		if (c2 && !way_.c2) return false;
		const int each = answer_bytes(way_, c2, q);
		buffer_.resize((size_t)count * each);
		if (!done(mmc_read_cd(cd_, buffer_.data(), lsn, CDIO_MMC_READ_TYPE_CDDA, false, false, 0, true, false, !c2 ? 0 : way_.c2 == 296 ? 2 : 1, q ? 2 : 0, (uint16_t)each, (uint32_t)count))) {
			if (why) *why = "the drive could not read there";
			return false;
		}
		take_apart(buffer_.data(), count, way_, audio, c2, q);
		return true;
	}

	// READ CD-DA (0xD8) of Plextor's and others' old drives: audio alone, 2352 bytes a sector.
	bool read_cdda(int32_t lsn, int count, uint8_t* audio) {
		mmc_cdb_t cdb{};
		cdb.field[0] = 0xd8;
		for (int b = 0; b < 4; ++b) {
			cdb.field[2 + b] = (uint8_t)((uint32_t)lsn >> (24 - 8 * b));
			cdb.field[6 + b] = (uint8_t)((uint32_t)count >> (24 - 8 * b));
		}
		return done(mmc_run_cmd_len(cd_, 48000, &cdb, 12, SCSI_MMC_DATA_READ, (unsigned)count * kCdSectorBytes, audio));
	}

	bool c2() override {
		if (image_) return false;
		if (c2_asked_) return c2_;
		c2_asked_ = true;
		wait_ready();
		std::vector<uint8_t> audio(kCdSectorBytes), pointers(kCdC2Bytes);
		const int32_t at = cd_audio_tracks(toc_).front().start;
		const ReadWay asked = way_;
		for (const int bytes : {294, 296}) {
			way_ = {ReadWay::By::ReadCd, bytes, 1, false};
			c2_ = c2_ || read_audio(at, 1, audio.data(), pointers.data(), nullptr, nullptr);
		}
		way_ = asked;
		return c2_;
	}

	bool q_with_audio(int& skew) override {
		if (image_) return false;
		if (!q_asked_) {
			q_asked_ = true;
			wait_ready();
			q_ = q_skew_of(*this, q_skew_);
		}
		skew = q_skew_;
		return q_;
	}

	bool read_q(int32_t lsn, uint8_t q[12]) override {
		if (image_ || plain_) return false;
		uint8_t block[kCdSectorBytes + 16];
		if (!done(mmc_read_cd(cd_, block, lsn, CDIO_MMC_READ_TYPE_CDDA, false, false, 0, true, false, 0, 2, (uint16_t)sizeof block, 1))) return false;
		std::memcpy(q, block + kCdSectorBytes, 12);
		return true;
	}

	std::string isrc(int track) override {
		if (image_) return {};
		std::string out;
		if (char* s = mmc_get_track_isrc(cd_, (track_t)track)) {
			if (!refused()) out = trimmed(s);
			cdio_free(s);
		}
		// Two letters of a country, three letters or figures of an owner, two figures of a year,
		// five of a recording.
		auto is = [&](size_t from, size_t to, int (*kind)(int)) {
			for (size_t i = from; i < to; ++i)
				if (!kind((unsigned char)out[i])) return false;
			return true;
		};
		const bool form = out.size() == 12 && is(0, 2, isupper) && is(2, 5, isalnum) && is(5, 12, isdigit);
		return form ? out : std::string();
	}

	std::string mcn() override {
		std::string out;
		if (char* s = cdio_get_mcn(cd_)) {
			if (image_ || !refused()) out = trimmed(s);
			cdio_free(s);
		}
		// Thirteen figures (an EAN), not all of them nought.
		if (out.size() != 13 || out.find_first_not_of("0123456789") != std::string::npos || out.find_first_not_of('0') == std::string::npos) out.clear();
		return out;
	}

	bool cd_text(CdText& disc, std::vector<CdText>& tracks) override {
		// By the drive's command where it takes commands (libcdio's own way reads the table of
		// contents through the system first: see toc_by_command); an image's is its cue sheet's.
		cdtext_t* text = nullptr;
		bool own = false;
		if (!image_ && !plain_) {
			// Into a buffer of our own (libcdio's mmc_read_cdtext sizes one by the drive's first
			// answer and then believes its second), and no more of it than the buffer holds.
			std::vector<uint8_t> reply(4 + 512 * 18);
			mmc_cdb_t cdb{};
			CDIO_MMC_SET_COMMAND(cdb.field, CDIO_MMC_GPCMD_READ_TOC);
			cdb.field[1] = CDIO_CDROM_MSF;
			cdb.field[2] = CDIO_MMC_READTOC_FMT_CDTEXT;
			cdb.field[7] = (uint8_t)(reply.size() >> 8);
			cdb.field[8] = (uint8_t)(reply.size() & 0xff);
			if (done(mmc_run_cmd(cd_, 10000, &cdb, SCSI_MMC_DATA_READ, (unsigned)reply.size(), reply.data())))
				if (const size_t bytes = cdtext_bytes(reply.data(), reply.size()); bytes > 0) {
					text = cdtext_init();
					own = true;
					if (cdtext_data_init(text, reply.data() + 4, bytes) != 0) {
						cdtext_destroy(text);
						text = nullptr;
						own = false;
					}
				}
		} else text = cdio_get_cdtext(cd_);
		if (!text) return false;
		disc = texts_of(text, 0);
		tracks.clear();
		for (const CdAudioTrack& t : cd_audio_tracks(toc_)) tracks.push_back(texts_of(text, t.number));
		if (own) cdtext_destroy(text);
		return true;
	}

	bool read_as_music(int32_t lsn, int count, uint8_t* audio) override {
		return cdio_read_audio_sectors(cd_, audio, lsn, (uint32_t)count) == DRIVER_OP_SUCCESS;
	}

	std::string last_answer() override {
		if (image_) return {};
		std::string out = "driver " + std::to_string((int)last_) + ", sense";
		cdio_mmc_request_sense_t* sense = nullptr;
		const int length = mmc_last_cmd_sense(cd_, &sense);
		if (length <= 0 || !sense) out += " none";
		else
			for (int i = 0; i < std::min(length, 18); ++i) {
				char byte[8];
				std::snprintf(byte, sizeof byte, " %02X", reinterpret_cast<const uint8_t*>(sense)[i]);
				out += byte;
			}
		if (sense) cdio_free(sense);
		return out;
	}

	// libcdio makes commands of 16 sectors at most and sends several for more. Asked for 24, the
	// answer to the first of two was lost on Windows, where only the drive's sense says that it
	// refused (done()): 16 sectors came as silence without a word, until 2026-12-23.
	int largest_read() const override { return 16; }

	void set_speed(int kbs) override {
		if (!image_ && !plain_) mmc_set_speed(cd_, kbs > 0 ? kbs : 0xffff, 0);
	}

	double clock() override {
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

private:
	CdIo_t* cd_;
	std::string device_;
	bool image_;
	CdToc toc_;
	DriveIdentity identity_;
	// A drive that has stopped turning refuses reads until it turns again (seconds): what is
	// asked of it once and remembered must not be asked meanwhile. Seen: a drive idle for ten
	// minutes was found to give no Q with its audio, and gave it a minute later (most likely it
	// refused the reads while it started turning).
	void wait_ready() {
		std::vector<uint8_t> one(kCdSectorBytes);
		const int32_t at = cd_audio_tracks(toc_).front().start;
		for (int i = 0; i < 50 && !read_audio(at, 1, one.data(), nullptr, nullptr, nullptr); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
	}

	// Whether READ CD reaches the drive. On Windows a program that may only read the device
	// (libcdio opens it for writing too where it can, which commands need) gets plain reads
	// of audio through the system's own call and nothing else. A drive that has not started
	// turning refuses both for a while: plain reads count only where READ CD still fails right
	// after one that worked.
	void find_way() {
		std::vector<uint8_t> one(kCdSectorBytes);
		const int32_t at = cd_audio_tracks(toc_).front().start;
		auto command = [&] {
			return done(mmc_read_cd(cd_, one.data(), at, CDIO_MMC_READ_TYPE_CDDA, false, false, 0, true, false, 0, 0, kCdSectorBytes, 1));
		};
		for (int i = 0; i < 50; ++i) {
			if (command()) return;
			if (cdio_read_audio_sectors(cd_, one.data(), at, 1) == DRIVER_OP_SUCCESS && !command()) {
				plain_ = true;
				return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
	}

	driver_return_code_t last_ = DRIVER_OP_SUCCESS;
	bool plain_ = false;
	bool c2_asked_ = false, c2_ = false;
	bool q_asked_ = false, q_ = false;
	int q_skew_ = 0;
	std::vector<uint8_t> buffer_;
};

}  // namespace

std::unique_ptr<RipDrive> open_rip_drive(const std::string& device, std::string* why) {
	static std::once_flag once;
	std::call_once(once, [] { cdio_log_set_handler(quiet); });
	const bool image = is_image(device);
	CdIo_t* cd = cdio_open(device.c_str(), image ? DRIVER_BINCUE : DRIVER_DEVICE);
	if (!cd) {
		if (why) *why = "the drive " + device + " could not be opened (is a disc in it?)";
		return nullptr;
	}
	auto drive = std::make_unique<CdioRipDrive>(cd, device, image);
	if (!drive->load(why)) return nullptr;
	return drive;
}

}  // namespace arietta
