// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/cd_drive.h"

#include <cdio/cdio.h>
#include <cdio/cdtext.h>
#include <cdio/logging.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#ifdef __linux__
#include <fcntl.h>
#include <linux/cdrom.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace arietta {

namespace fs = std::filesystem;

namespace {

// libcdio says what it thinks of every drive it opens on the terminal; only its errors are kept.
void quiet(cdio_log_level_t level, const char* message) {
	if (level >= CDIO_LOG_ERROR && message) std::fprintf(stderr, "arietta: libcdio: %s\n", message);
}
void keep_libcdio_quiet() {
	static std::once_flag once;
	std::call_once(once, [] { cdio_log_set_handler(quiet); });
}

bool is_image(const std::string& device) {
	return device.size() > 4 && (device.compare(device.size() - 4, 4, ".cue") == 0 || device.compare(device.size() - 4, 4, ".CUE") == 0);
}

CdIo_t* open_disc(const std::string& device) {
	keep_libcdio_quiet();
	return cdio_open(device.c_str(), is_image(device) ? DRIVER_BINCUE : DRIVER_DEVICE);
}

struct Closer {
	void operator()(CdIo_t* p) const { cdio_destroy(p); }
};
using Disc = std::unique_ptr<CdIo_t, Closer>;

std::string text_of(cdtext_t* text, cdtext_field_t field, int track) {
	if (!text) return {};
	const char* s = cdtext_get_const(text, field, (track_t)track);
	std::string out = s ? s : "";
	while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
	return out;
}

CdText texts(cdtext_t* text, int track) {
	CdText t;
	t.title = text_of(text, CDTEXT_FIELD_TITLE, track);
	t.performer = text_of(text, CDTEXT_FIELD_PERFORMER, track);
	t.songwriter = text_of(text, CDTEXT_FIELD_SONGWRITER, track);
	t.composer = text_of(text, CDTEXT_FIELD_COMPOSER, track);
	t.arranger = text_of(text, CDTEXT_FIELD_ARRANGER, track);
	t.genre = text_of(text, CDTEXT_FIELD_GENRE, track);
	t.message = text_of(text, CDTEXT_FIELD_MESSAGE, track);
	return t;
}

bool toc_of(CdIo_t* cd, CdToc& toc) {
	const track_t first = cdio_get_first_track_num(cd), count = cdio_get_num_tracks(cd);
	if (first == CDIO_INVALID_TRACK || count == CDIO_INVALID_TRACK || count == 0) return false;
	toc.tracks.clear();
	for (track_t t = first; t < first + count; ++t) {
		const lsn_t start = cdio_get_track_lsn(cd, t);
		if (start == CDIO_INVALID_LSN) return false;
		toc.tracks.push_back({(int)t, (int32_t)start, cdio_get_track_format(cd, t) == TRACK_FORMAT_AUDIO, cdio_get_track_preemphasis(cd, t) == CDIO_TRACK_FLAG_TRUE});
	}
	const lsn_t leadout = cdio_get_track_lsn(cd, CDIO_CDROM_LEADOUT_TRACK);
	if (leadout == CDIO_INVALID_LSN) return false;
	toc.leadout = (int32_t)leadout;
	return true;
}

// The music of a disc in a drive, read ahead of what is played: one reader for each drive while
// a track of its disc is open, shared by the tracks (the player opens the next track before it
// lets go of the one that ends, or that a jump leaves), so the drive reads on across a change of
// track as a CD player does, and a track begins from what is read already.
//
// **It reads one disc, the one that was in the drive when it was made.** A reader that has rested
// for longer than a disc is changed in (a pause: what it reads ahead is full), or that was given
// nothing by the drive, asks which disc is in the drive before it reads on: another one is never
// read under the old one's name.
//
// **Plain reads, and why** (measured 2026-12-06 on a slim USB DVD writer): libcdio's paranoia hands nothing out until it has read and checked a whole block of
// the size it takes the drive's cache to be (1200 sectors, 16 seconds), and to check it reads
// elsewhere first and comes back. In its full mode a block took 6 to 12 seconds, so the music
// stopped every quarter of a minute (played for 12 seconds, then stopped for 10, on every
// disc tried); with every check switched off a block still took 6 seconds;
// with blocks small enough to ride out, the drive's seeks of 1.6 seconds left it barely as fast
// as the music. Read plainly, the same drive gives 2.7 times as fast as the music plays and never
// keeps a read waiting more than a third of a second. The drive's own error correction is what a
// CD player has too; a sector it cannot give is asked for again on its own, then passed over as
// silence and counted.
class CdReader {
public:
	// The reader of the disc `id` ("": of whatever disc is there): the one there is, if it reads
	// that disc and still can, else one made anew, of the disc that is in the drive now.
	static std::shared_ptr<CdReader> of(const std::string& device, const std::string& id) {
		const auto serves = [&](const std::shared_ptr<CdReader>& there) { return there && (id.empty() || there->id() == id) && there->reads(); };
		{
			std::lock_guard lock(registry_mutex());
			if (std::shared_ptr<CdReader> there = registry()[device].lock(); serves(there)) return there;
		}
		// Opened without the registry held: a drive may take seconds to answer.
		auto made = std::make_shared<CdReader>(device);
		std::lock_guard lock(registry_mutex());
		std::weak_ptr<CdReader>& slot = registry()[device];
		if (std::shared_ptr<CdReader> there = slot.lock(); serves(there)) return there;
		slot = made;
		return made;
	}
	explicit CdReader(const std::string& device) : device_(device) {
		cd_.reset(open_disc(device));
		if (!cd_) throw SourceError("the drive " + device + " could not be opened (is a disc in it?)");
		CdToc toc;
		if (!toc_of(cd_.get(), toc)) throw SourceError("the disc in " + device + " could not be read");
		id_ = musicbrainz_disc_id(toc);
		tracks_ = cd_audio_tracks(toc);
		if (tracks_.empty()) throw SourceError("the disc in " + device + " holds no music");
		cdtext_t* text = cdio_get_cdtext(cd_.get());
		album_ = texts(text, 0);
		for (const CdAudioTrack& t : tracks_) track_text_.push_back(texts(text, t.number));
		end_ = tracks_.back().end;
		base_ = next_ = end_;              // nothing asked for yet
		// For the tests only: a drive that takes so long for each read, sectors it cannot read.
		if (const char* slow = std::getenv("ARIETTA_CD_SLOW_DRIVE")) slow_ms_ = std::atoi(slow);
		if (const char* bad = std::getenv("ARIETTA_CD_BAD_SECTORS")) std::sscanf(bad, "%d-%d", &bad_from_, &bad_to_);
		ring_.resize((size_t)kRing * kCdSectorBytes);
		bad_.resize(kRing);
		thread_ = std::thread([this] { run(); });
	}
	~CdReader() {
		{
			std::lock_guard lock(mutex_);
			stop_ = true;
		}
		wake_.notify_all();
		thread_.join();
	}
	CdReader(const CdReader&) = delete;
	CdReader& operator=(const CdReader&) = delete;

	const std::string& id() const { return id_; }
	const std::vector<CdAudioTrack>& tracks() const { return tracks_; }
	const CdText& album() const { return album_; }
	const CdText& text_of(size_t track) const { return track_text_[track]; }
	// Whether its disc is still there to be read, as far as is known.
	bool reads() {
		std::lock_guard lock(mutex_);
		return !other_ && broken_at_ == INT32_MAX;
	}

	// Copies the sectors from `at` on (none at or past `end`) into `out`, at least one and at most
	// `most`, as many as are read: waits for the first. `damaged` counts those the drive could not
	// give. 0 at `end`; SourceError where the disc can no longer be read.
	size_t take(int32_t at, int32_t end, uint8_t* out, size_t most, uint64_t& damaged) {
		end = std::min(end, end_);
		if (at >= end || most == 0) return 0;
		std::unique_lock lock(mutex_);
		for (;;) {
			if (at >= base_ && at < std::min(next_, broken_at_)) break;
			if (other_) throw SourceError("another disc is in the drive now");
			if (at >= broken_at_ && at < next_ + kReach) throw SourceError("the disc can no longer be read");
			if (at < base_ || at >= next_ + kReach || next_ >= end_ || next_ >= broken_at_) {
				// Elsewhere: the reading begins again there (what is on its way is not kept).
				++generation_;
				base_ = next_ = at;
				broken_at_ = INT32_MAX;
				unread_ = 0;
			}
			taken_ = at;
			wake_.notify_all();
			come_.wait(lock);
		}
		const size_t n = (size_t)std::min<int32_t>({(int32_t)std::min<size_t>(most, kRing), std::min(next_, broken_at_) - at, end - at});
		for (size_t i = 0; i < n; ++i) {
			const size_t slot = this->slot(at + (int32_t)i);
			std::memcpy(out + i * kCdSectorBytes, &ring_[slot * kCdSectorBytes], kCdSectorBytes);
			damaged += bad_[slot];
		}
		taken_ = at + (int32_t)n;
		wake_.notify_all();
		return n;
	}

private:
	static constexpr int32_t kChunk = 27;          // sectors a read (0.36 s)
	static constexpr int32_t kRing = 75 * 40;      // sectors held (40 s, 7 MB)
	static constexpr int32_t kBehind = 75 * 4;     // of them kept behind the place played, for a jump back
	static constexpr int32_t kReach = 75;          // a place this far beyond what is read is waited for, not jumped to
	static constexpr int kTries = 3;               // reads of a sector the drive will not give
	static constexpr int kGivesUp = 75;            // sectors in a row it gives nothing for: the disc is gone
	static constexpr std::chrono::milliseconds kRest{2000};   // no disc is changed for another in less

	static std::mutex& registry_mutex() {
		static std::mutex m;
		return m;
	}
	static std::map<std::string, std::weak_ptr<CdReader>>& registry() {
		static std::map<std::string, std::weak_ptr<CdReader>> r;
		return r;
	}

	size_t slot(int32_t sector) const { return (size_t)(((sector % kRing) + kRing) % kRing); }

	// One read of the drive into `into`: how many sectors, and which of them are silence.
	int32_t read_drive(int32_t at, int32_t n, uint8_t* into, uint8_t* bad) {
		if (slow_ms_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms_));
		const auto fails = [&](int32_t from, int32_t count) { return bad_from_ <= bad_to_ && from <= bad_to_ && from + count > bad_from_; };
		if (n > 1 && !fails(at, n) && cdio_read_audio_sectors(cd_.get(), into, at, (uint32_t)n) == DRIVER_OP_SUCCESS) {
			std::memset(bad, 0, (size_t)n);
			return n;
		}
		// Something in the way: sector by sector, each tried again, until the end of the piece.
		for (int32_t i = 0; i < n; ++i) {
			bool got = false;
			for (int t = 0; t < kTries && !got; ++t) {
				if (t > 0 && slow_ms_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms_));
				got = !fails(at + i, 1) && cdio_read_audio_sectors(cd_.get(), into + (size_t)i * kCdSectorBytes, at + i, 1) == DRIVER_OP_SUCCESS;
				if (!got && stopping()) return i;
			}
			if (!got) std::memset(into + (size_t)i * kCdSectorBytes, 0, kCdSectorBytes);
			bad[i] = !got;
		}
		return n;
	}
	// The disc that is in the drive now, by its table of contents: this one, another or none that
	// can be read. (By a handle of its own: libcdio reads the table once for each.)
	enum class Now { Same, Other, None };
	Now disc_now() {
		if (slow_ms_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms_));
		Disc cd(open_disc(device_));
		CdToc toc;
		if (!cd || !toc_of(cd.get(), toc)) return Now::None;
		if (musicbrainz_disc_id(toc) != id_) return Now::Other;
		cd_ = std::move(cd);
		return Now::Same;
	}
	bool stopping() {
		std::lock_guard lock(mutex_);
		return stop_;
	}

	void run() {
		std::vector<uint8_t> piece((size_t)kChunk * kCdSectorBytes);
		uint8_t bad[kChunk];
		auto last_read = std::chrono::steady_clock::now();
		std::unique_lock lock(mutex_);
		while (!stop_) {
			// What lies well behind the place played makes room.
			if (taken_ - kBehind > base_ && taken_ - kBehind <= next_) base_ = taken_ - kBehind;
			const int32_t room = kRing - (next_ - base_);
			const int32_t n = std::min({kChunk, end_ - next_, room});
			if (other_ || next_ >= end_ || next_ >= broken_at_ || n < std::min(kChunk, end_ - next_)) {
				wake_.wait(lock);
				continue;
			}
			if (unsure_ || std::chrono::steady_clock::now() - last_read > kRest) {
				lock.unlock();
				const Now now = disc_now();
				last_read = std::chrono::steady_clock::now();
				lock.lock();
				other_ = now == Now::Other;
				unsure_ = now == Now::None;
				if (unsure_) broken_at_ = next_;
				come_.notify_all();
				continue;
			}
			const int32_t at = next_;
			const uint64_t generation = generation_;
			lock.unlock();
			const int32_t got = read_drive(at, n, piece.data(), bad);
			last_read = std::chrono::steady_clock::now();
			lock.lock();
			if (generation != generation_ || got <= 0) continue;   // asked to read elsewhere meanwhile
			for (int32_t i = 0; i < got; ++i) {
				const size_t slot = this->slot(at + i);
				std::memcpy(&ring_[slot * kCdSectorBytes], piece.data() + (size_t)i * kCdSectorBytes, kCdSectorBytes);
				bad_[slot] = bad[i];
				unread_ = bad[i] ? unread_ + 1 : 0;
				if (unread_ >= kGivesUp && broken_at_ == INT32_MAX) {
					broken_at_ = at + i;
					unsure_ = true;
				}
			}
			next_ = at + got;
			come_.notify_all();
		}
	}

	const std::string device_;
	Disc cd_;
	std::string id_;
	std::vector<CdAudioTrack> tracks_;
	CdText album_;
	std::vector<CdText> track_text_;
	int slow_ms_ = 0, bad_from_ = 1, bad_to_ = 0;

	std::mutex mutex_;
	std::condition_variable wake_;     // for the reading thread: room, a new place, the end
	std::condition_variable come_;     // for the tracks: sectors read
	std::thread thread_;
	bool stop_ = false;
	std::vector<uint8_t> ring_, bad_;  // the sectors held, each at its number modulo kRing
	int32_t base_ = 0, next_ = 0;      // held: [base_, next_)
	int32_t end_ = 0;                  // where the disc's last track of music ends
	int32_t taken_ = 0;                // where the track being played has got to
	int32_t broken_at_ = INT32_MAX;    // from here the drive gives nothing any more
	int unread_ = 0;                   // sectors in a row it gave nothing for
	bool unsure_ = false;              // the drive gave nothing any more: its disc may be another by now
	bool other_ = false;               // it is: nothing more is read
	uint64_t generation_ = 0;          // another each time the reading begins elsewhere
};

// A track of a disc, from its drive's reader.
class CdSource final : public Source {
public:
	explicit CdSource(const TrackRef& ref) {
		std::string device, id;
		if (!parse_cd_path(ref.path, device, id)) throw SourceError("not a track of a disc: " + ref.path);
		reader_ = CdReader::of(device, id);
		if (!id.empty() && reader_->id() != id) throw SourceError("another disc is in the drive now");
		const std::vector<CdAudioTrack>& tracks = reader_->tracks();
		if (ref.subtrack < 0 || ref.subtrack >= (int)tracks.size()) throw SourceError("the disc has no track " + std::to_string(ref.subtrack + 1));
		track_ = tracks[(size_t)ref.subtrack];
		const CdText& album = reader_->album();
		const CdText& own = reader_->text_of((size_t)ref.subtrack);
		info_.title = own.title;
		info_.artist = !own.performer.empty() ? own.performer : album.performer;
		info_.album = album.title;
		info_.genre = album.genre;
		info_.track_number = (unsigned)ref.subtrack + 1;
		next_ = track_.start;

		format_.kind = SampleKind::PCM;
		format_.rate = kCdRate;
		format_.channels = 2;
		format_.pcm = PcmFormat::S16;
		format_.bits = 16;
	}

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return "CD"; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return track_.seconds(); }
	uint64_t damaged_frames() const override { return damaged_; }
	bool preemphasis() const { return track_.preemphasis; }

	size_t read(uint8_t* dst, size_t max_bytes) override {
		if (fault_) std::rethrow_exception(std::exchange(fault_, nullptr));
		max_bytes -= max_bytes % 4;
		size_t done = 0;
		while (done < max_bytes) {
			if (given_ == held_) {
				// Audio comes off a disc with the low byte first, from every drive there is, which
				// is the order Arietta keeps samples in: the bytes go on as they came.
				size_t n = 0;
				try {
					n = reader_->take(next_, track_.end, sectors_, kSectors, damaged_);
				} catch (const SourceError&) {
					// What came before it is handed out first; the fault comes at the next read.
					if (done == 0) throw;
					fault_ = std::current_exception();
					break;
				}
				if (n == 0) break;
				next_ += (int32_t)n;
				held_ = n * kCdSectorBytes;
				given_ = std::min(skip_, held_);
				skip_ = 0;
				continue;
			}
			const size_t n = std::min(max_bytes - done, held_ - given_);
			std::memcpy(dst + done, sectors_ + given_, n);
			given_ += n;
			done += n;
		}
		return done;
	}

	bool seek(double seconds) override {
		const int64_t frames = std::clamp<int64_t>((int64_t)(seconds * kCdRate + 0.5), 0, (int64_t)(track_.end - track_.start) * kCdSectorFrames);
		next_ = track_.start + (int32_t)(frames / kCdSectorFrames);
		held_ = given_ = 0;
		skip_ = (size_t)(frames % kCdSectorFrames) * 4;
		fault_ = nullptr;
		return true;
	}

private:
	static constexpr size_t kSectors = 8;

	std::shared_ptr<CdReader> reader_;
	CdAudioTrack track_;
	AudioFormat format_;
	TrackInfo info_;
	int32_t next_ = 0;                 // the sector to take next
	uint8_t sectors_[kSectors * kCdSectorBytes] = {};
	size_t held_ = 0, given_ = 0;      // bytes of `sectors_` there are, and of them handed out
	size_t skip_ = 0;                  // bytes of the next sector before the place a seek asked for
	uint64_t damaged_ = 0;
	std::exception_ptr fault_;         // met after some audio of a read; raised at the next
};

}  // namespace

bool cd_support() { return true; }

std::vector<std::string> cd_drives() {
	std::vector<std::string> out;
	if (const char* given = std::getenv("ARIETTA_CD_DRIVES")) {
#ifdef _WIN32
		const char between = ';';
#else
		const char between = ':';
#endif
		std::string all = given;
		size_t at = 0;
		while (at <= all.size()) {
			const size_t end = std::min(all.find(between, at), all.size());
			if (end > at) out.push_back(all.substr(at, end - at));
			at = end + 1;
		}
		return out;
	}
#ifdef __linux__
	// The kernel's names for optical drives: sr0, sr1 ...
	std::error_code ec;
	for (const fs::directory_entry& e : fs::directory_iterator("/sys/class/block", ec)) {
		const std::string name = e.path().filename().generic_string();
		if (name.rfind("sr", 0) == 0) out.push_back("/dev/" + name);
	}
	std::sort(out.begin(), out.end());
#else
	keep_libcdio_quiet();
	if (char** devices = cdio_get_devices(DRIVER_DEVICE)) {
		for (char** d = devices; *d; ++d) out.push_back(*d);
		cdio_free_device_list(devices);
	}
#ifndef _WIN32
	// Where the system has no drive, libcdio names the usual one all the same.
	std::erase_if(out, [](const std::string& d) { std::error_code ec; return !fs::exists(d, ec); });
#endif
#endif
	return out;
}

DiscState disc_state(const std::string& device, bool* changed, bool known) {
	if (changed) *changed = false;
	if (is_image(device)) {
		std::error_code ec;
		return fs::exists(device, ec) ? DiscState::Disc : DiscState::Gone;
	}
#ifdef __linux__
	// Without O_NONBLOCK an open would wait for the disc and close the tray of some drives.
	const int fd = ::open(device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return errno == EACCES || errno == EPERM ? DiscState::NoAccess : errno == EBUSY ? DiscState::NotReady : DiscState::Gone;
	DiscState state = DiscState::Gone;
	const int drive = ::ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT);
	if (drive < 0 || drive == CDS_NO_DISC || drive == CDS_TRAY_OPEN) {
		state = DiscState::Empty;
	} else if (drive == CDS_DRIVE_NOT_READY) {
		state = DiscState::NotReady;
	} else {
		// A disc (or a drive that cannot say: CDS_NO_INFO). What kind, from the table of contents:
		// the kernel reads it from the drive anew for that, a command for each track, so a disc
		// the caller knows is not asked about again unless it may have changed.
		const bool other = ::ioctl(fd, CDROM_MEDIA_CHANGED, CDSL_CURRENT) > 0;
		if (changed) *changed = other;
		if (known && !other && drive == CDS_DISC_OK) {
			state = DiscState::Disc;
		} else {
			const int kind = ::ioctl(fd, CDROM_DISC_STATUS, 0);
			state = kind == CDS_AUDIO || kind == CDS_MIXED || (kind == CDS_NO_INFO && drive == CDS_DISC_OK) ? DiscState::Disc
			        : kind < 0 || kind == CDS_NO_DISC || kind == CDS_NO_INFO                              ? DiscState::Empty
			                                                                                               : DiscState::NoAudio;
			if (changed && state == DiscState::Empty) *changed = false;
		}
	}
	::close(fd);
	return state;
#else
	// The disc is known by its table of contents, read at every look: nothing cheaper tells a
	// disc taken out from one that stayed here (on Linux the drive's status does, and drivers may
	// not report the change), so a known disc is not taken on trust. Neither libcdio's kind of
	// disc nor its "changed" is asked: on Windows, libcdio up to 2.4.0 asks the drive a question
	// about DVDs first, and takes the refusal a CD drive gives for an answer (it says a command
	// succeeded whenever Windows passed it on), so every CD was a DVD there and the window saw no
	// music (2026-12-09, the first CD in a real Windows computer's drive). The kinds of the tracks
	// come from the table itself.
	(void)known;
	static std::mutex tables_mutex;
	static std::map<std::string, std::string> tables;   // each drive's table at the last look
	Disc cd(open_disc(device));
	CdToc toc;
	const bool read = cd && toc_of(cd.get(), toc);
	std::string table;
	if (read) {
		for (const CdTocTrack& t : toc.tracks) table += std::to_string(t.start) + (t.audio ? "a " : "d ");
		table += std::to_string(toc.leadout);
	}
	{
		std::lock_guard lock(tables_mutex);
		std::string& before = tables[device];
		if (changed) *changed = read && !before.empty() && before != table;
		before = table;
	}
	if (!read) return DiscState::Empty;
	return std::any_of(toc.tracks.begin(), toc.tracks.end(), [](const CdTocTrack& t) { return t.audio; }) ? DiscState::Disc : DiscState::NoAudio;
#endif
}

double CdDisc::seconds() const {
	double s = 0;
	for (const CdAudioTrack& t : tracks) s += t.seconds();
	return s;
}

bool read_cd(const std::string& device, CdDisc& disc, std::string* why) {
	disc = {};
	disc.device = device;
	// For the tests: a drive that takes this many milliseconds to answer (one spinning up).
	if (const char* slow = std::getenv("ARIETTA_CD_SLOW_TABLE")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
	Disc cd(open_disc(device));
	if (!cd) {
		if (why) *why = "the drive could not be opened";
		return false;
	}
	CdToc toc;
	if (!toc_of(cd.get(), toc)) {
		if (why) *why = "its table of contents could not be read";
		return false;
	}
	disc.tracks = cd_audio_tracks(toc);
	if (disc.tracks.empty()) {
		if (why) *why = "it holds no music";
		return false;
	}
	disc.id = musicbrainz_disc_id(toc);
	disc.toc = musicbrainz_toc(toc);
	cdtext_t* text = cdio_get_cdtext(cd.get());
	disc.text = texts(text, 0);
	for (const CdAudioTrack& t : disc.tracks) disc.track_text.push_back(texts(text, t.number));
	if (char* mcn = cdio_get_mcn(cd.get())) {
		const std::string number = mcn;
		cdio_free(mcn);
		// Discs without one say zeros. Only in its form (thirteen digits): libcdio's way to it may
		// hand over what a refused command left in its buffer (see disc_state).
		if (number.size() == 13 && std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
		    std::any_of(number.begin(), number.end(), [](char c) { return c >= '1' && c <= '9'; }))
			disc.barcode = number;
	}
	return true;
}

bool eject_cd(const std::string& device, std::string* why) {
	if (is_image(device)) {
		if (why) *why = "an image of a disc has no tray";
		return false;
	}
	keep_libcdio_quiet();
	const driver_return_code_t done = cdio_eject_media_drive(device.c_str());
	if (done == DRIVER_OP_SUCCESS) return true;
	if (why) *why = done == DRIVER_OP_NOT_PERMITTED ? "the system does not allow it" : done == DRIVER_OP_UNSUPPORTED ? "the drive cannot open its tray by itself" : "the drive did not open (a program may be using it)";
	return false;
}

std::unique_ptr<Source> open_cd_track(const TrackRef& ref) {
	auto track = std::make_unique<CdSource>(ref);
	track->set_emphasised(track->preemphasis());
	return track;
}

}  // namespace arietta
