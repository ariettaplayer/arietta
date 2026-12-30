// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/rip_job.h"

#include <taglib/fileref.h>
#include <taglib/tpropertymap.h>
#include <taglib/tvariant.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <stdexcept>

#include "engine/ctdb_repair.h"
#include "engine/file_seek.h"
#include "engine/file_swap.h"
#include "engine/output_report.h"
#include "engine/processor.h"
#include "engine/version.h"
#include "library/checked_stream.h"
#include "library/convert.h"
#include "library/cover.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

// Ways of making guesses (one for each column beyond reach) that are tried at most.
constexpr size_t kMostTries = 256;


constexpr int64_t kArSkip = 5 * kCdSectorFrames;

std::string msf(int64_t sectors) {
	char s[32];
	std::snprintf(s, sizeof s, "%02lld:%02lld:%02lld", (long long)(sectors / 75 / 60), (long long)(sectors / 75 % 60), (long long)(sectors % 75));
	return s;
}

// "4:12.33" for people: minutes, seconds and hundredths.
std::string clock_text(int64_t frames) {
	const int64_t hundredths = frames * 100 / kCdRate;
	char s[32];
	std::snprintf(s, sizeof s, "%lld:%02lld.%02lld", (long long)(hundredths / 6000), (long long)(hundredths / 100 % 60), (long long)(hundredths % 100));
	return s;
}

// "1:05:12" or "4:07": a length of time, to the second.
std::string duration_text(double seconds) {
	const long s = (long)(seconds + 0.5);
	char text[32];
	if (s >= 3600) std::snprintf(text, sizeof text, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	else std::snprintf(text, sizeof text, "%ld:%02ld", s / 60, s % 60);
	return text;
}

std::string hex(uint32_t v) {
	char s[16];
	std::snprintf(s, sizeof s, "%08X", v);
	return s;
}

std::string quoted(std::string s) {
	std::replace(s.begin(), s.end(), '"', '\'');
	return "\"" + s + "\"";
}

double peak_of(const std::vector<uint8_t>& audio) {
	int most = 0;
	for (size_t i = 0; i + 1 < audio.size(); i += 2) {
		const int v = (int16_t)(audio[i] | audio[i + 1] << 8);
		most = std::max(most, v < 0 ? -v : v);
	}
	return most / 32768.0;
}

bool silent(const std::vector<uint8_t>& audio) {
	return std::all_of(audio.begin(), audio.end(), [](uint8_t b) { return b == 0; });
}

std::string verdict_words(RipVerdict v) {
	switch (v) {
		case RipVerdict::Accurate: return "accurate";
		case RipVerdict::Agreed: return "read twice alike (not proved by a database)";
		case RipVerdict::Doubtful: return "doubtful";
		case RipVerdict::Stopped: return "not finished";
		case RipVerdict::Repaired: return "repaired with the CUETools database, and then accurate";
		case RipVerdict::Mended: return "mended with the CUETools database's parity as far as it reaches, not proven";
		case RipVerdict::ReadOnce: return "read once, every doubt settled (not proved by a database)";
	}
	return "";
}

std::vector<uint8_t> from_base64(const std::string& text) {
	std::vector<uint8_t> out;
	uint32_t bits = 0;
	int have = 0;
	for (const char c : text) {
		int v;
		if (c >= 'A' && c <= 'Z') v = c - 'A';
		else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
		else if (c >= '0' && c <= '9') v = c - '0' + 52;
		else if (c == '+') v = 62;
		else if (c == '/') v = 63;
		else if (c == '=') break;
		else continue;
		bits = bits << 6 | (uint32_t)v;
		have += 6;
		if (have >= 8) {
			have -= 8;
			out.push_back((uint8_t)(bits >> have));
		}
	}
	return out;
}

// The samples of tracks a repair may yet change, kept on the disk beside the rip until the end (a
// disc of tracks no database proves would be 800 MB in memory), and removed with it.
class Spool {
public:
	void put(size_t key, const std::vector<uint8_t>& samples) {
		if (!file_) {
			std::string why;
			if (!path_.empty()) file_ = WorkingFile::make(working_copy_name(path_.generic_string()), &why);
			if (!file_) throw std::runtime_error("could not keep the samples a repair may change (" + why + ")");
		}
		if (!seek_to(file_->file(), size_) || std::fwrite(samples.data(), 1, samples.size(), file_->file()) != samples.size())
			throw std::runtime_error("could not keep the samples a repair may change (is the disk full?)");
		kept_[key] = {size_, samples.size()};
		size_ += samples.size();
	}
	std::vector<uint8_t> get(size_t key) {
		const auto [at, size] = kept_.at(key);
		std::vector<uint8_t> s(size);
		if (!file_ || !seek_to(file_->file(), at) || std::fread(s.data(), 1, size, file_->file()) != size) throw std::runtime_error("could not read back the samples kept for a repair");
		return s;
	}
	void place(const fs::path& path) { path_ = path; }
	const std::map<size_t, std::pair<uint64_t, size_t>>& kept() const { return kept_; }
	// Nothing kept, and its room given back.
	void drop() {
		file_.reset();
		kept_.clear();
		size_ = 0;
	}

private:
	fs::path path_;
	std::unique_ptr<WorkingFile> file_;     // (gone from the disk with this)
	uint64_t size_ = 0;
	std::map<size_t, std::pair<uint64_t, size_t>> kept_;
};

// The log of a rip that has only begun: an empty file that says its folder is taken. Gone again where nothing came of it.
class Taken {
public:
	~Taken() { leave(); }
	bool take(const fs::path& log) {
		std::FILE* f = std::fopen(log.generic_string().c_str(), "wbx");      // (x: only where there is none)
		if (!f) return false;
		std::fclose(f);
		log_ = log;
		mark_of(log_.generic_string(), mark_);
		return true;
	}
	// The empty file, whose place the log may take.
	const FileMark& mark() const { return mark_; }
	void leave() {
		std::error_code ec;
		if (!log_.empty() && fs::file_size(log_, ec) == 0 && !ec) fs::remove(log_, ec);
		log_.clear();
	}

private:
	fs::path log_;
	FileMark mark_;
};

AudioFormat cd_format() {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = kCdRate;
	f.channels = 2;
	f.bits = 16;
	f.pcm = PcmFormat::S16;
	return f;
}

// A fetch that says, in words, what came of it.
bool ask(const RipFetch& fetch, const std::string& url, std::string& body, std::string& said) {
	if (!fetch) {
		said = "not asked";
		return false;
	}
	std::string why;
	if (!fetch(url, body, why)) {
		said = why.empty() ? "could not be asked" : why;
		return false;
	}
	return true;
}

// A file made beside its place to it. A disc takes an hour: what has come there meanwhile is left alone, and the
// file goes beside it as "... (2)". `mine`: in the place of the one written there before, as long as it is that one
// (a listener may be putting names into the first tracks while the last are read): the same file, or where what was
// written into it is known, a file of the same time that holds that and nothing else. Where it went.
struct Written {
	FileMark mark;
	std::string holds;                      // sum_of() what was written; empty where not known
};

std::string put_in_place(WorkingFile& work, const std::string& path, const Written* mine) {
	std::string why;
	const auto no = [&](const std::string& what) {
		std::error_code e;
		fs::remove(work.name(), e);
		throw std::runtime_error("the file could not be put in its place: " + what);
	};
	if (!work.in_place()) throw std::runtime_error("the new file is no longer where it was made (is another program at work there?)");
	if (!work.leave()) no("it could not be closed");
	if (mine) {
		FileMark now;
		const bool same = mark_of(path, now) && (!mine->holds.empty() ? now.size == mine->mark.size && now.written == mine->mark.written && sum_of(path) == mine->holds : now == mine->mark);
		if (!same) no("the one there was changed meanwhile, and is left as it is");
		std::error_code e;
		fs::rename(work.name(), path, e);
		if (e) no(e.message());
		return path;
	}
	const fs::path meant(path);
	for (int n = 1; n < 1000; ++n) {
		const std::string to = n == 1 ? path : (meant.parent_path() / (meant.stem().generic_string() + " (" + std::to_string(n) + ")" + meant.extension().generic_string())).generic_string();
		const Placed placed = take_free_place(work.name(), to, &why);
		if (placed == Placed::Yes) return to;
		if (placed == Placed::No) break;
	}
	no(why);
	return {};
}

struct Writer {
	EncodeAs as;
	unsigned kbps;
	std::string path;
	std::unique_ptr<WorkingFile> work;
	std::unique_ptr<Encoder> encoder;       // (behind the file it writes into: gone before it)
	std::unique_ptr<Processor> resampler;   // for a kind that takes no 44.1 kHz (Opus: 48)
	std::vector<uint8_t> resampled;

	void open(const std::string& out) {
		path = out;
		encoder.reset();
		std::string why;
		work = WorkingFile::make(working_copy_name(out), &why);
		if (!work) throw std::runtime_error(why);
		AudioFormat in = cd_format();
		if (const uint32_t rate = rate_for(in.rate, UINT32_MAX, encode_rates(as)); rate != in.rate) {
			resampler = make_resampler(in, rate);
			if (!resampler) throw std::runtime_error("the CD's audio cannot be resampled to " + std::to_string(rate) + " Hz");
			in = resampler->output_format();
		}
		encoder = std::make_unique<Encoder>(work->file(), in, EncodeOptions{as, kbps});
	}
	void write(const std::vector<uint8_t>& audio) {
		if (audio.empty()) return;
		if (!resampler) return encoder->write(audio.data(), audio.size());
		resampled.clear();
		resampler->process(audio.data(), audio.size(), resampled);
		if (!resampled.empty()) encoder->write(resampled.data(), resampled.size());
	}
	void finish() {
		if (resampler) {
			resampled.clear();
			resampler->finish(resampled);
			if (!resampled.empty()) encoder->write(resampled.data(), resampled.size());
		}
		encoder->finish();
		encoder.reset();
	}
	// A second of silence written as the rip's files will be, and taken away again: what stands in
	// the way of them is said before a disc is read for an hour, not after. Throws the reason.
	void try_out(const fs::path& folder) {
		open((folder / (std::string("trial") + encode_kind(as).ending)).generic_string());
		write(std::vector<uint8_t>((size_t)kCdRate * 4));
		finish();
		work.reset();
	}
	// The file whole, with its names, in its place.
	void close(const TagLib::PropertyMap& tags, const Picture* picture, const Written* mine = nullptr) {
		finish();
		CheckedStream stream(work->file(), work->name());      // TagLib's own would pass over what a full disk did not take
		bool saved;
		{
			TagLib::FileRef ref(&stream, false);
			if (ref.isNull()) throw std::runtime_error("the new file cannot be read for its tags");
			ref.file()->setProperties(tags);
			if (picture) {
				TagLib::VariantMap p;
				p["data"] = TagLib::ByteVector((const char*)picture->data.data(), (unsigned)picture->data.size());
				p["mimeType"] = TagLib::String(picture->mime, TagLib::String::UTF8);
				p["pictureType"] = TagLib::String("Front Cover");
				p["description"] = TagLib::String();
				ref.file()->setComplexProperties("PICTURE", {p});
			}
			saved = ref.save();
		}
		stream.close();
		if (!saved) throw std::runtime_error("the names could not be written into " + path);
		path = put_in_place(*work, path, mine);
		work.reset();
	}
	// (A file that did not get to its place is not left behind: WorkingFile.)
};

void put(TagLib::PropertyMap& map, const char* key, const std::string& value) {
	if (!value.empty()) map.replace(key, TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
}

std::string text_file(const std::string& path, const std::string& text, const FileMark* mine = nullptr) {
	std::string why;
	const std::unique_ptr<WorkingFile> work = WorkingFile::make(working_copy_name(path), &why);
	if (!work || std::fwrite(text.data(), 1, text.size(), work->file()) != text.size()) throw std::runtime_error("could not write " + path + (why.empty() ? "" : ": " + why));
	FileMark now;
	const Written there{mine ? *mine : FileMark{}, {}};
	return put_in_place(*work, path, mine && mark_of(path, now) && now == *mine ? &there : nullptr);
}

std::string now_text() {
	const std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char s[64];
	std::strftime(s, sizeof s, "%Y-%m-%d %H:%M", &tm);
	return s;
}

// What a disc AccurateRip knows says of the drive's read offset: `found` at every offset it may have
// (accuraterip_offsets), the disc told from others by its ids. Settled, and never looked for again,
// where the offset the drive list names is among them, or where two different discs or more have shown one
// offset, and no other as often: the last kMostDiscs of them are remembered, since a disc known only as
// another pressing may come between two that say the same. Until then the list's offset stays, also for a
// disc that is not found at it: that disc is most likely another pressing, and one disc does not overrule
// the list. For a drive that is not in the list the best of this disc's is taken meanwhile. Returns why
// it is not settled, in words for the log; "" where it is.
std::string settle_offset(DriveTraits& traits, const std::vector<AccurateRipOffset>& found, const std::string& disc) {
	if (found.empty()) return "";
	const auto at = [&](int offset) {
		return std::find_if(found.begin(), found.end(), [&](const AccurateRipOffset& f) { return f.offset == offset; });
	};
	const auto by = [](const AccurateRipOffset& f) { return " by AccurateRip (" + std::to_string(f.tracks) + (f.tracks == 1 ? " track" : " tracks") + ")"; };
	const auto settle = [&](const AccurateRipOffset& f, const std::string& from) {
		traits.offset = f.offset;
		traits.offset_known = true;
		traits.offset_listed = false;
		traits.offset_from = from;
		traits.met.clear();
		return std::string();
	};
	if (traits.offset_listed)
		if (const auto f = at(traits.offset); f != found.end()) return settle(*f, "found on this disc" + by(*f) + "; the drive list says the same");
	// This disc beside the earlier ones (the same disc again tells nothing new), and how many showed each offset.
	constexpr size_t kMostDiscs = 8, kMostOffsets = 64;
	std::erase_if(traits.met, [&](const DriveTraits::Met& m) { return m.disc == disc; });
	if (traits.met.size() >= kMostDiscs) traits.met.erase(traits.met.begin(), traits.met.end() - (ptrdiff_t)(kMostDiscs - 1));
	DriveTraits::Met now{disc, {}};
	for (size_t i = 0; i < found.size() && i < kMostOffsets; ++i) now.offsets.push_back(found[i].offset);
	traits.met.push_back(std::move(now));
	std::map<int, int> shown;
	int most = 0;
	for (const DriveTraits::Met& m : traits.met)
		for (const int offset : m.offsets) most = std::max(most, ++shown[offset]);
	const auto as_often = [&](int offset) {
		const auto s = shown.find(offset);
		return s != shown.end() && s->second == most;
	};
	const auto best = std::find_if(found.begin(), found.end(), [&](const AccurateRipOffset& f) { return as_often(f.offset); });
	const bool alone = std::count_if(shown.begin(), shown.end(), [&](const auto& s) { return s.second == most; }) == 1;
	if (most >= 2 && alone && best != found.end())
		return settle(*best, "found on " + (most == 2 ? std::string("two") : std::to_string(most)) + " discs" + by(*best) + (traits.offset_listed ? "; the drive list says " + std::to_string(traits.offset) : ""));
	const auto elsewhere = [&] {
		char here[16];
		std::snprintf(here, sizeof here, "%+d", found.front().offset);
		return std::string("AccurateRip has this disc only as read at ") + here + ": most likely another pressing of it, so ";
	};
	if (traits.offset_listed) return elsewhere() + "the drive list's offset is kept (another disc that says the same would change it)";
	// The one it was read at so far, where that was shown as often as any other.
	const bool kept = !traits.offset_from.empty() && as_often(traits.offset);
	if (best == found.end() && kept) return elsewhere() + "the offset earlier discs were found at is kept";
	const auto f = kept && at(traits.offset) != found.end() ? at(traits.offset) : best != found.end() ? best : found.begin();
	traits.offset = f->offset;
	traits.offset_from = "found on this disc" + by(*f);
	return "to be confirmed by another disc: this one may be another pressing than the drive's offset is found by";
}

}  // namespace

std::string rip_folder_name(const RipNames& names) {
	const std::string artist = names.album_artist.empty() ? "Unknown artist" : names.album_artist;
	const std::string album = names.album.empty() ? "Unknown album" : names.album;
	return safe_file_name(artist) + "/" + safe_file_name(album);
}

std::string rip_file_name(const RipNames& names, const RipTrack& track, bool various) {
	char number[16];
	if (names.discs > 1) std::snprintf(number, sizeof number, "%d-%02d ", std::max(names.disc, 1), track.number);
	else std::snprintf(number, sizeof number, "%02d ", track.number);
	std::string title = track.title.empty() ? (track.number == 0 ? "Hidden track" : "Track " + std::to_string(track.number)) : track.title;
	if (various && !track.artist.empty()) title = track.artist + " - " + title;
	return safe_file_name(number + title, 120);
}

double rip_time_left(const RipTiming& t) {
	if (t.copied <= 0 || t.copying <= 0) return -1;
	const double first = t.copying / (double)t.copied;   // a second reading takes as long as the first
	const double again = t.once ? 0 : t.finished > 0 ? t.again / (double)t.finished : first;
	const double settling = t.finished > 0 ? t.settling / (double)t.finished : 0;
	// Damage lies in places: that the tracks done with took longer than a second reading is taken for the whole disc's way
	// only as far as much of it is done with (until a scratch on track 1 was, a rip of half an hour was said to take two).
	double after = again + settling;
	if (after > first && t.finished > 0) {
		const double done = (double)t.finished, doubt = (double)t.sectors / 5;
		after = (after * done + first * doubt) / (done + doubt);
	}
	const double copying_left = first * (double)std::max<int64_t>(0, t.sectors - t.copied);
	return copying_left + std::max(0.0, after * (double)std::max<int64_t>(0, t.sectors - t.finished) - t.now_after);
}

RipReport rip_disc(RipDrive& drive, const DriveTraits& given, const RipNames& names, const RipOptions& options,
                   const std::function<bool(const RipProgress&)>& progress) {
	RipReport report;
	report.traits = given;
	DriveTraits& traits = report.traits;
	traits.kbs = traits.trials = 0;
	traits.changes.clear();
	traits.trying = traits.reading = 0;
	traits.nothing = 0;
	traits.next_nothing = DriveTraits{}.next_nothing;
	traits.stalls = 0;
	traits.next_search = 1;
	traits.stalled = false;
	traits.vain = 0;
	traits.begun = traits.marks_in_blocks = false;
	traits.memory_sure = traits.memory_holds = 0;
	traits.held_after = traits.too_little = 0;
	traits.elsewhere = traits.emptyings = 0;
	traits.jump = 0;
	traits.from_memory = DriveTraits{}.from_memory;
	traits.asked = 0;
	traits.asked_at.clear();
	traits.read_at.clear();
	// (slow_gave stays: what came after seconds while the drive was tried may lie in its memory now.)
	traits.shunned.clear();
	traits.proven.clear();
	traits.disproved.clear();
	// What a reader found of the drive while it read holds for those after it.
	const auto learn = [](DriveTraits& to, const DriveTraits& from) {
		to.way = from.way;
		to.pace = from.pace;
		to.kbs = from.kbs;
		to.q = from.q;
		to.trials = from.trials;
		to.changes = from.changes;
		to.q_slow = from.q_slow;
		to.trying = from.trying;
		to.nothing = from.nothing;
		to.next_nothing = from.next_nothing;
		to.reading = from.reading;
		to.stalls = from.stalls;
		to.next_search = from.next_search;
		to.stalled = from.stalled;
		to.vain = from.vain;
		to.caches = from.caches;
		to.untimed = from.untimed;
		to.memory_sure = from.memory_sure;
		to.memory_holds = from.memory_holds;
		to.held_after = from.held_after;
		to.too_little = from.too_little;
		to.jump = from.jump;
		to.begun = from.begun;
		to.elsewhere = from.elsewhere;
		to.emptyings = from.emptyings;
		to.from_memory = from.from_memory;
		to.marks_in_blocks = from.marks_in_blocks;
		to.asked = from.asked;
		to.asked_at = from.asked_at;
		to.read_at = from.read_at;
		to.failed = from.failed;
		to.cache_sectors = from.cache_sectors;
		to.slow_gave = from.slow_gave;
		to.shunned = from.shunned;
		to.proven = from.proven;
		to.disproved = from.disproved;
	};
	const CdToc& toc = drive.toc();
	const std::vector<CdAudioTrack> audio = cd_audio_tracks(toc);
	if (audio.empty()) {
		report.problem = "the disc holds no music";
		return report;
	}
	bool going = true;
	RipProgress at;
	at.tracks = (int)audio.size();
	// Told to stop before it began: nothing is asked of the drive.
	at.doing = "Reading the disc's table";
	if (progress && !progress(at)) {
		report.problem = "stopped";
		return report;
	}
	if (!traits.tried) {                   // nothing is known of its pointers and its Q (as SecureReader has it)
		traits.way = ReadWay{ReadWay::By::ReadCd, 0, 16, false};
		traits.q = false;
	}
	drive.set_way(traits.way);
	// A drive keeps the speed the last program set, so a rip would read as slowly as whatever came
	// before it: every rip begins at the drive's highest, and the log says what it was.
	report.speed_was = drive.speeds();
	drive.set_speed(0);
	report.speed = drive.speeds();
	// How long each stage takes, for the log (by the drive's clock, which the tests' drive keeps).
	const double began = drive.clock();
	double stage_began = began;
	auto clock_stage = [&](RipStage next) {
		const double now = drive.clock();
		report.seconds[(size_t)at.stage] += now - stage_began;
		stage_began = now;
		at.stage = next;
	};
	auto say = [&](RipStage stage, const std::string& doing, double part) {
		at.doing = doing;
		if (stage != at.stage) clock_stage(stage);
		at.part = std::clamp(part, 0.0, 1.0);
		if (progress && !progress(at)) going = false;
		return going;
	};

	// What the disc says of itself.
	say(RipStage::Table, "Reading the disc's table", 0);
	bool subchannel = false;
	const std::vector<int32_t> pauses = going ? find_pauses(drive, &subchannel, &report.pauses_unknown, [&] { return say(RipStage::Table, "Looking for the pauses between the tracks", 0); }) : std::vector<int32_t>();
	const std::string mcn = going && say(RipStage::Table, at.doing, 0) ? drive.mcn() : std::string();
	// A compilation: most tracks by somebody other than the album's artist (one guest is not one).
	const bool various = [&] {
		size_t others = 0;
		for (const RipTrackNames& t : names.tracks) others += !t.artist.empty() && t.artist != names.album_artist;
		return others * 2 > names.tracks.size();
	}();

	// What other people's drives read.
	report.ar_id = accuraterip_id(toc);
	std::vector<AccurateRipPressing> pressings;
	if (going && say(RipStage::AccurateRip, "Asking AccurateRip", 0)) {
		std::string body, said;
		if (ask(options.fetch, report.ar_id.url(), body, said)) {
			pressings = parse_accuraterip(body, report.ar_id);
			report.ar_said = pressings.empty() ? "not in the database" : std::to_string(pressings.size()) + (pressings.size() == 1 ? " pressing" : " pressings") + " in the database";
		} else report.ar_said = said == "404" || said.find("404") != std::string::npos ? "not in the database" : said;
	}
	if (going && say(RipStage::Ctdb, "Asking the CUETools database", 0)) {
		std::string body, said;
		if (ask(options.fetch, ctdb_lookup_url(toc), body, said)) {
			report.ctdb.asked = true;
			report.ctdb.entries = parse_ctdb(body);
			for (const CtdbEntry& e : report.ctdb.entries) report.ctdb.total += e.confidence;
			report.ctdb.said = report.ctdb.entries.empty() ? "not in the database"
			                                               : std::to_string(report.ctdb.entries.size()) + (report.ctdb.entries.size() == 1 ? " entry" : " entries") + " in the database";
		} else report.ctdb.said = said.find("404") != std::string::npos ? "not in the database" : said;
	}

	// The drive's offset, from the disc where AccurateRip knows it (settle_offset).
	if (going && !traits.offset_known && !pressings.empty()) {
		say(RipStage::Offset, "Finding the drive's read offset", 0);
		const int reach = 2940;
		std::vector<std::vector<uint8_t>> around;
		DriveTraits raw = traits;
		raw.offset = 0;
		ReadOptions looked;
		looked.progress = [&](int64_t, int64_t) { return say(RipStage::Offset, at.doing, 0); };
		for (const CdAudioTrack& t : audio) {
			if (!going) break;
			if (t.end - t.start < 460 || around.size() >= 6) {
				around.emplace_back();
				continue;
			}
			const int64_t s450 = ((int64_t)t.start + 450) * kCdSectorFrames;
			SecureReader r(drive, raw, s450 - reach, s450 + kCdSectorFrames + reach, looked);
			around.push_back(r.copy() ? r.audio() : std::vector<uint8_t>());
			learn(raw, r.traits());
			learn(traits, raw);
		}
		if (going) report.offset_said = settle_offset(traits, accuraterip_offsets(pressings, around, reach), report.ar_id.text());
	}

	const std::string ending = encode_kind(options.as).ending;
	const std::string stem = safe_file_name(names.album.empty() ? "Audio CD" : names.album) + (names.discs > 1 ? " (disc " + std::to_string(std::max(names.disc, 1)) + ")" : "");
	Picture picture;
	bool have_picture = false;
	if (!names.picture.empty()) {
		AlbumRow row;
		row.cover = names.picture;
		have_picture = load_cover(row, picture);
	}

	auto tags_for = [&](const RipTrack& t) {
		TagLib::PropertyMap map;
		put(map, "ALBUM", names.album);
		put(map, "ALBUMARTIST", names.album_artist);
		put(map, "DATE", names.date);
		put(map, "GENRE", names.genre);
		put(map, "LABEL", names.label);
		put(map, "CATALOGNUMBER", names.catalogue);
		put(map, "BARCODE", mcn);
		put(map, "MUSICBRAINZ_ALBUMID", names.musicbrainz_release);
		put(map, "MUSICBRAINZ_DISCID", names.musicbrainz_disc);
		if (names.discs > 1) {
			put(map, "DISCNUMBER", std::to_string(std::max(names.disc, 1)));
			put(map, "DISCTOTAL", std::to_string(names.discs));
		}
		if (!options.one_file) {
			put(map, "TITLE", t.title.empty() ? (t.number == 0 ? "Hidden track" : "Track " + std::to_string(t.number)) : t.title);
			put(map, "ARTIST", t.artist.empty() ? names.album_artist : t.artist);
			put(map, "TRACKNUMBER", std::to_string(t.number));
			put(map, "TRACKTOTAL", std::to_string(audio.size()));
			put(map, "ISRC", t.isrc);
			put(map, "COMPOSER", t.composer);
		} else {
			put(map, "TITLE", names.album);
			put(map, "ARTIST", names.album_artist);
		}
		put(map, signature_key(options.as).c_str(), signature());
		return map;
	};

	// The tracks to read: music hidden before track 1 first, where there is room for it (what lies
	// before the first song of a disc that begins with data is that data).
	struct Plan {
		RipTrack t;
		int64_t from = 0, to = 0;       // frames
		int audio_index = -1;           // in `audio`; -1 for the hidden track
	};
	std::vector<Plan> plan;
	if (options.hidden_track && audio.front().start > 0 && toc.tracks.front().audio) {
		Plan p;
		p.t.number = 0;
		p.t.start = 0;
		p.t.end = audio.front().start;
		p.from = 0;
		p.to = (int64_t)audio.front().start * kCdSectorFrames;
		plan.push_back(p);
	}
	for (size_t i = 0; i < audio.size(); ++i) {
		Plan p;
		p.audio_index = (int)i;
		p.t.number = audio[i].number;
		p.t.start = audio[i].start;
		p.t.end = audio[i].end;
		p.t.pause = i < pauses.size() && pauses[i] >= 0 && pauses[i] < audio[i].start ? audio[i].start - pauses[i] : 0;
		if (i == 0 && pauses.size() && pauses[0] == -150) p.t.pause = 150;
		p.t.preemphasis = audio[i].preemphasis;
		// (A drive looks through seconds of each track for it.)
		if (going && say(RipStage::Codes, "Reading the tracks' codes", 0)) p.t.isrc = drive.isrc(audio[i].number);
		if (i < names.tracks.size()) {
			p.t.title = names.tracks[i].title;
			p.t.artist = names.tracks[i].artist;
			p.t.composer = names.tracks[i].composer;
		}
		p.from = (int64_t)audio[i].start * kCdSectorFrames;
		p.to = (int64_t)audio[i].end * kCdSectorFrames;
		plan.push_back(p);
	}

	if (!going) {
		report.problem = "stopped";
		return report;
	}

	// The folder. A rip never replaces a file that is there (another disc of the same names, a set
	// whose discs' places are not known, this disc ripped before): where any file it would write is
	// there, it takes "Album (2)", "(3)" and so on, and says so.
	const fs::path meant = fs::path(options.folder) / fs::path(rip_folder_name(names));
	std::vector<std::string> will_write = {stem + ".cue", stem + ".log", stem + ending};
	for (const Plan& p : plan) will_write.push_back(rip_file_name(names, p.t, various) + ending);
	const auto free_for_us = [&](const fs::path& f) {
		return std::none_of(will_write.begin(), will_write.end(), [&](const std::string& name) {
			std::error_code e;
			return fs::symlink_status(f / name, e).type() != fs::file_type::not_found;   // (a fault counts as there)
		});
	};
	fs::path folder = meant;
	for (int n = 2; !free_for_us(folder); ++n) {
		if (n > 999) {
			report.problem = "every folder from " + meant.generic_string() + " to (999) holds files of the same names";
			return report;
		}
		folder = meant.parent_path() / (meant.filename().generic_string() + " (" + std::to_string(n) + ")");
	}
	// The folder is this rip's from here on: its log is there at once, made only where there is none, so another
	// rip that runs at the same time (a second drive, the command line beside the window) takes the next.
	Taken taken;
	std::error_code made;
	bool new_folder = false;
	for (int n = 2;; ++n) {
		new_folder = fs::create_directories(folder, made);
		if (made) {
			report.problem = "the folder " + folder.generic_string() + " could not be made: " + made.message();
			return report;
		}
		if (taken.take(folder / (stem + ".log"))) break;
		if (free_for_us(folder)) break;           // (it cannot be made there at all: try_out below says why)
		do folder = meant.parent_path() / (meant.filename().generic_string() + " (" + std::to_string(n) + ")");
		while (!free_for_us(folder) && ++n <= 999);
		if (n > 999) {
			report.problem = "every folder from " + meant.generic_string() + " to (999) holds files of the same names";
			return report;
		}
	}
	report.folder = folder.generic_string();
	if (folder != meant) report.folder_meant = meant.generic_string();
	try {
		Writer{options.as, options.kbps, {}, {}, {}, {}, {}}.try_out(folder);
	} catch (const std::exception& e) {
		report.problem = std::string("nothing was read, since the files could not be written: ") + e.what();
		taken.leave();
		if (new_folder) fs::remove(folder, made);   // (only where it is empty)
		return report;
	}

	CtdbSum disc_sum(toc);
	// The entry of the CUETools database a rip could be mended with: of this very table, with
	// parity, the most rips. Its syndromes are worked out as the tracks come (a file of one disc
	// is not mended: it would have to be written again whole).
	int mend_with = -1;
	for (size_t i = 0; i < report.ctdb.entries.size(); ++i) {
		const CtdbEntry& e = report.ctdb.entries[i];
		if (e.parity_url.empty() || e.npar < 2 || e.npar > 64 || e.toc != ctdb_toc(toc)) continue;
		if (mend_with < 0 || e.confidence > report.ctdb.entries[(size_t)mend_with].confidence) mend_with = (int)i;
	}
	std::unique_ptr<CtdbSyndromes> syndromes;
	if (mend_with >= 0 && !options.one_file) syndromes = std::make_unique<CtdbSyndromes>(toc, report.ctdb.entries[(size_t)mend_with].npar);
	std::vector<CtdbDoubt> doubtful;   // samples of unproved tracks the reading doubted, for the repair
	std::vector<bool> tells_place(audio.size(), false);   // tracks whose sum in the CUETools database would be another some samples on
	Spool unproved;   // the samples of tracks the databases did not prove, by place in report.tracks
	std::map<size_t, std::pair<int64_t, int64_t>> proved_part;   // and of those they proved but for the ends of the disc, the frames they did
	unproved.place(folder / "repair.samples");
	Writer one{options.as, options.kbps, {}, {}, {}, {}, {}};
	bool one_open = false;
	std::map<std::string, Written> written;        // the files of the tracks that may be mended, as they were when they came to their places
	const double share = 1.0 / (double)plan.size();
	// For the time left: what the tracks have taken so far.
	RipTiming timing;
	for (const Plan& p : plan) timing.sectors += (p.to - p.from) / kCdSectorFrames;
	auto once_now = [&] { return options.read_once && options.read_once(); };
	// The stretch of audio[i] the databases' sums prove where they agree (AccurateRip leaves out the first
	// track's first sectors and the last one's last, the CUETools database more of them), and whether
	// the reading left a doubt outside it. A sector that never settled counts, and one in which the
	// music broke off into silence at every read (the drive's, most likely); of a sector over a
	// track's border what lies in the track.
	const auto proof_of = [&](size_t i, bool by_ar, bool by_ctdb) {
		const bool first = i == 0, last = i + 1 == audio.size();
		const int64_t from = (int64_t)audio[i].start * kCdSectorFrames, to = (int64_t)audio[i].end * kCdSectorFrames;
		std::pair<int64_t, int64_t> proof{from, from};
		if (by_ctdb) proof = {first ? ctdb_span(toc).from : from, last ? ctdb_span(toc).to : to};
		if (by_ar) proof = {from + (first ? kArSkip - 1 : 0), to - (last ? kArSkip : 0)};   // (the longer of the two)
		return proof;
	};
	const auto doubts_outside = [&](const RipTrack& t, std::pair<int64_t, int64_t> proof) {
		const int64_t from = (int64_t)t.start * kCdSectorFrames, to = (int64_t)t.end * kCdSectorFrames;
		return std::any_of(t.suspects.begin(), t.suspects.end(), [&](const Suspect& s) {
			if (s.settled && !(s.dead && s.ways == 1)) return false;
			const int64_t at = (int64_t)s.lsn * kCdSectorFrames - traits.offset, a = std::max(at, from), b = std::min(at + kCdSectorFrames, to);
			return a < b && (a < proof.first || b > proof.second);
		});
	};
	try {
		for (size_t k = 0; k < plan.size() && going; ++k) {
			Plan& p = plan[k];
			RipTrack& t = p.t;
			const bool first = p.audio_index == 0, last = p.audio_index == (int)audio.size() - 1;
			at.track = t.number;
			const std::string name = t.number == 0 ? "the music before track 1" : "track " + std::to_string(t.number);
			double stage_from = 0, stage_part = 0.6;
			ReadOptions reading = options.reading;
			std::string doing;
			RipStage stage = RipStage::Reading;
			const int64_t sectors = (p.to - p.from) / kCdSectorFrames;
			const int64_t copied_before = timing.copied;
			const double copying_before = timing.copying;
			const double track_began = drive.clock();
			double after_began = 0;   // when its first reading ended
			reading.progress = [&](int64_t done, int64_t total) {
				const double now = drive.clock();
				if (stage == RipStage::Reading) {
					timing.copied = copied_before + std::min(done, sectors);
					timing.copying = copying_before + (now - track_began);
				} else timing.now_after = now - after_began;
				timing.once = once_now();
				at.pace = timing.copying > 0 ? (double)timing.copied * kCdSectorFrames / kCdRate / timing.copying : 0;
				at.seconds_left = rip_time_left(timing);
				return say(stage, doing, (double)k * share + share * (stage_from + stage_part * (total > 0 ? (double)done / (double)total : 1.0)));
			};
			SecureReader r(drive, traits, p.from, p.to, reading);
			doing = "Reading " + name;
			if (!r.copy()) break;
			timing.copied = copied_before + sectors;
			timing.copying = copying_before + (drive.clock() - track_began);
			after_began = drive.clock();
			timing.now_after = 0;
			// Done with as soon as it is known to be nothing: its time counts as its first reading's.
			auto done_with = [&](double again_seconds, double settling_seconds) {
				timing.finished += sectors;
				timing.again += again_seconds;
				timing.settling += settling_seconds;
				timing.now_after = 0;
			};
			std::vector<uint8_t> samples = r.audio();
			t.copy_crc = crc32_of(samples.data(), samples.size());
			bool read_again = false;
			if (t.number == 0 && silent(samples)) {
				// Nothing hidden there, and no track; but silence is also what a drive gives in place of what
				// it cannot read, so it is read twice, and what the drive was not sure of until it is.
				doing = "Reading " + name + " again";
				stage = RipStage::ReadingAgain;
				stage_from = 0.6;
				stage_part = 0.4;
				if (!r.test() || !r.settle()) break;
				read_again = true;
				samples = r.audio();
				if (silent(samples)) {
					// What never came for certain is said: music may be there.
					std::vector<bool> unread((size_t)sectors, false);
					const auto not_certain = [&](int32_t lsn) {
						const int64_t a = (int64_t)lsn * kCdSectorFrames - traits.offset;
						for (const int64_t f : {a, a + kCdSectorFrames - 1})
							if (f >= p.from && f < p.to) unread[(size_t)((f - p.from) / kCdSectorFrames)] = true;
					};
					for (const Suspect& s : r.suspects()) {
						if (!s.settled) not_certain(s.lsn);
					}
					// (Nor is silence certain that came again from the drive's memory.)
					for (const int32_t lsn : r.unconfirmed()) not_certain(lsn);
					report.pregap_unread = (int)std::count(unread.begin(), unread.end(), true);
					report.pregap_sectors = (int)sectors;
					learn(traits, r.traits());
					done_with(0, 0);
					continue;
				}
			}

			// What the databases say of the first reading.
			auto check = [&](const std::vector<uint8_t>& s, int64_t& proven_from, int64_t& proven_to) {
				proven_from = proven_to = 0;
				if (p.audio_index < 0) return false;
				t.ar = accuraterip_crc(s.data(), (int64_t)s.size() / 4, first, last);
				t.ar_match = accuraterip_match(pressings, (size_t)p.audio_index, t.ar);
				CtdbSum own(toc);
				own.add(p.from, s.data(), s.size() / 4);
				const int ctdb = ctdb_track_confidence(report.ctdb.entries, (size_t)p.audio_index, own.track((size_t)p.audio_index));
				const bool proved = t.ar_match.accurate() || ctdb > 0;
				if (proved) std::tie(proven_from, proven_to) = proof_of((size_t)p.audio_index, t.ar_match.accurate(), ctdb > 0);
				t.ctdb_confidence = ctdb;
				return proved;
			};
			int64_t keep_from = 0, keep_to = 0;
			const bool proved = check(samples, keep_from, keep_to);
			stage_from = 0.6;
			stage_part = 0.3;
			// Read once where the listener chose so and nothing proves it: what a second reading
			// would have shown is looked for in the first (the drive's silence), and read again with
			// what the drive flagged or did not give.
			const bool once = !proved && !read_again && once_now();
			if (read_again) {
			} else if (once) {
				if (report.read_once_from < 0) report.read_once_from = t.number;
			} else {
				doing = proved && !options.always_test ? "Checking the ends of " + name : "Reading " + name + " again";
				stage = proved && !options.always_test ? RipStage::Checking : RipStage::ReadingAgain;
				if (!r.test(proved && !options.always_test ? keep_from : 0, proved && !options.always_test ? keep_to : 0)) break;
			}
			// Where the music breaks off into silence: read again, also where two readings agree (a
			// drive gives its silence the same way at every read; seen on a damaged disc, whose
			// first track came alike twice with audible gaps).
			r.doubt_dead_silence();
			const double settle_began = drive.clock();
			stage_from = 0.9;
			stage_part = 0.1;
			doing = once ? "Reading what the drive doubted in " + name : "Reading what differed in " + name;
			stage = RipStage::Settling;
			if (!r.settle()) break;
			done_with(settle_began - after_began, drive.clock() - settle_began);
			samples = r.audio();
			t.seconds = drive.clock() - track_began;
			t.test_crc = crc32_of(samples.data(), samples.size());
			t.tested = r.tested();
			t.sectors = r.sectors();
			t.sectors_tested = r.tested_sectors();
			const bool proved_now = check(samples, keep_from, keep_to);
			t.suspects = r.suspects();
			t.stalls = r.stalls();
			t.changes.assign(r.traits().changes.begin() + (ptrdiff_t)traits.changes.size(), r.traits().changes.end());
			learn(traits, r.traits());
			t.silent_frames = r.silent_frames();
			t.peak = peak_of(samples);
			// A track the databases prove is right however its sectors came, as far as the proof
			// reaches: a sector that never settled (kept from its most frequent values) counts
			// against it only outside that stretch (the first sectors of the first track and the
			// last of the last, which no sum covers). Until 2026-12-09 any such sector made a track
			// doubtful though both databases agreed with it to the sample.
			const bool doubt = doubts_outside(t, {p.from, p.from}), unproved_doubt = !proved_now ? doubt : doubts_outside(t, {keep_from, keep_to});
			// AccurateRip knows this pressing where the track's sector 450 as read is among its
			// rips' sums (as the offset is found): a track it then does not have as read is not right
			// somewhere, however alike the readings came. Until 2026-12-11 such a track could be
			// "read twice alike".
			if (p.audio_index >= 0 && samples.size() >= (size_t)451 * kCdSectorBytes) {
				const uint32_t sum450 = accuraterip_crc450(samples.data() + (size_t)450 * kCdSectorBytes);
				for (const AccurateRipPressing& pressing : pressings)
					if ((size_t)p.audio_index < pressing.size() && pressing[(size_t)p.audio_index].crc450 != 0 && pressing[(size_t)p.audio_index].crc450 == sum450)
						t.ar_pressing = true;
			}
			// (Nor is one accurate at an end that was read once for certain and no sum covers.)
			for (const int32_t lsn : r.unconfirmed()) {
				const int64_t f = (int64_t)lsn * kCdSectorFrames - traits.offset, a = std::max(f, p.from), b = std::min(f + kCdSectorFrames, p.to);
				if (a < b && (!proved_now || a < keep_from || b > keep_to)) t.unconfirmed.push_back(lsn);
			}
			t.verdict = proved_now && !unproved_doubt                    ? !t.unconfirmed.empty() ? RipVerdict::ReadOnce : RipVerdict::Accurate
			            : doubt || (t.ar_pressing && !t.ar_match.accurate()) ? RipVerdict::Doubtful
			            : once || !t.unconfirmed.empty()                    ? RipVerdict::ReadOnce
			                                                             : RipVerdict::Agreed;
			if (p.audio_index >= 0) {
				disc_sum.add(p.from, samples.data(), samples.size() / 4);
				if (syndromes) {
					const auto [covered, end] = disc_sum.covers((size_t)p.audio_index);
					const int64_t a = std::max(covered, p.from), b = std::min(end, p.from + (int64_t)samples.size() / 4);
					tells_place[(size_t)p.audio_index] = b > a && ctdb_tells_place(samples.data() + (a - p.from) * 4, (size_t)(b - a));
				}
				if (syndromes) syndromes->add(p.from, samples.data(), samples.size() / 4);
				if (syndromes && t.verdict != RipVerdict::Accurate) {
					try {
						unproved.put(report.tracks.size(), samples);
						if (proved_now) proved_part[report.tracks.size()] = {keep_from, keep_to};
						const std::vector<CtdbDoubt> d = r.doubtful_words();
						doubtful.insert(doubtful.end(), d.begin(), d.end());
					} catch (const std::exception& e) {
						// Without room for them the tracks are ripped all the same, and nothing is mended.
						unproved.drop();
						syndromes.reset();
						doubtful.clear();
						report.repair.tried = true;
						report.repair.said = e.what();
					}
				}
			}

			// Into its file.
			if (options.one_file) {
				if (!one_open) {
					one.open((folder / (stem + ending)).generic_string());
					one_open = true;
				}
				one.write(samples);
				t.file = one.path;
			} else {
				Writer w{options.as, options.kbps, {}, {}, {}, {}, {}};
				w.open((folder / (rip_file_name(names, t, various) + ending)).generic_string());
				w.write(samples);
				w.close(tags_for(t), have_picture ? &picture : nullptr);
				t.file = w.path;
				if (syndromes && t.verdict != RipVerdict::Accurate) {
					Written& it = written[t.file];
					mark_of(t.file, it.mark);
					it.holds = sum_of(t.file);
				}
				report.files.push_back(t.file);
			}
			report.tracks.push_back(t);
		}
		if (one_open && going) {
			RipTrack whole;
			one.close(tags_for(whole), have_picture ? &picture : nullptr);
			report.files.push_back(one.path);
		}
	} catch (const std::exception& e) {
		report.problem = e.what();
	}

	// The disc as a whole in the CUETools database.
	auto disc_known = [&](uint32_t crc) {
		for (size_t i = 0; i < report.ctdb.entries.size(); ++i)
			if (report.ctdb.entries[i].crc == crc) {
				report.ctdb.matched = (int)i;
				report.ctdb.confidence = report.ctdb.entries[i].confidence;
			}
		return report.ctdb.matched >= 0;
	};
	if (going && report.problem.empty() && !disc_known(disc_sum.disc()) && syndromes) {
		// Mended where the database's parity says what is wrong and the disc's CRC then agrees.
		RipRepair& rr = report.repair;
		const CtdbEntry& e = report.ctdb.entries[(size_t)mend_with];
		rr.tried = true;
		say(RipStage::Repairing, "Mending the rip with the CUETools database", 1);
		std::string parity, why;
		const std::vector<uint8_t> part0 = from_base64(e.syndrome);
		bool fits = !part0.empty();
		if (!syndromes->complete()) rr.said = "not every track was read in full";
		else if (!ask(options.fetch, e.parity_url, parity, why)) rr.said = "its parity could not be fetched: " + why;
		else if (parity.size() < (size_t)e.npar * kCtdbStrideWords * 2) rr.said = "its parity is too short";
		else {
			// The first column of the parity, which the entry also names, must be what came.
			for (size_t k = 0; fits && k < part0.size() / 2 && (int)k < e.npar; ++k)
				fits = (uint8_t)parity[2 * k * kCtdbStrideWords] == part0[2 * k] && (uint8_t)parity[2 * k * kCtdbStrideWords + 1] == part0[2 * k + 1];
			if (!fits) rr.said = "its parity does not fit its entry";
		}
		if (rr.said.empty()) {
			const CtdbRepair plan = ctdb_plan_repair(*syndromes, parity, doubtful);
			// Each fix to the unproved track it falls in. A column that would change a track the
			// databases prove has been decoded wrongly: none of its fixes is made.
			const int64_t music_from = syndromes->span().music_from;
			auto column_of = [&](const CtdbFix& f) { return (int)(((f.frame - music_from) * 2 + f.channel) % kCtdbStrideWords); };
			auto unproved_track = [&](int64_t frame) -> std::optional<size_t> {
				for (const auto& [i, kept] : unproved.kept())
					if (frame >= (int64_t)report.tracks[i].start * kCdSectorFrames && frame < (int64_t)report.tracks[i].end * kCdSectorFrames) {
						// (Of a track that is proved but for its ends, only those.)
						const auto part = proved_part.find(i);
						if (part != proved_part.end() && frame >= part->second.first && frame < part->second.second) return std::nullopt;
						return i;
					}
				return std::nullopt;
			};
			std::set<int> wrong_columns;
			std::map<size_t, std::vector<CtdbFix>> by_track;
			for (const CtdbFix& f : plan.fixes) {
				if (const auto i = unproved_track(f.frame)) by_track[*i].push_back(f);
				else wrong_columns.insert(column_of(f));
			}
			if (!wrong_columns.empty())
				for (auto& [i, fixes] : by_track) std::erase_if(fixes, [&](const CtdbFix& f) { return wrong_columns.count(column_of(f)) > 0; });
			std::erase_if(by_track, [](const auto& kv) { return kv.second.empty(); });
			// The guesses for the columns beyond reach, but those that would change a proven track.
			std::map<int, std::vector<const CtdbGuess*>> guesses;
			for (const CtdbGuess& g : plan.guesses)
				if (std::all_of(g.fixes.begin(), g.fixes.end(), [&](const CtdbFix& f) { return unproved_track(f.frame).has_value(); }))
					guesses[g.column].push_back(&g);
			// Of each unproved track, how many of its doubted samples lie in columns beyond reach:
			// the parity cannot put those right, whatever else it does.
			if (!plan.beyond_columns.empty()) {
				std::vector<bool> hopeless((size_t)kCtdbStrideWords, false);
				for (const int c : plan.beyond_columns) hopeless[(size_t)c] = true;
				for (const auto& [i, kept] : unproved.kept()) {
					RipTrack& t = report.tracks[i];
					const int64_t from = (int64_t)t.start * kCdSectorFrames * 2, to = (int64_t)t.end * kCdSectorFrames * 2;
					int64_t in_track = 0, out_of_reach = 0;
					for (const CtdbDoubt& v : doubtful) {
						if (v.word < from || v.word >= to) continue;
						++in_track;
						if (v.word >= music_from * 2 && hopeless[(size_t)((v.word - music_from * 2) % kCtdbStrideWords)]) ++out_of_reach;
					}
					if (out_of_reach > 0)
						t.mending = std::to_string(out_of_reach) + " of its " + std::to_string(in_track) + " doubted samples lie where the parity cannot put anything right (other tracks' damage takes all of it there)";
				}
			}
			// The whole disc where every column could be put right and its CRC then is the entry's;
			// where some could not, with a guess for each of them that gives the entry's CRC.
			bool whole = false;
			if (wrong_columns.empty() && (!by_track.empty() || !guesses.empty())) {
				if (plan.ok) whole = ctdb_mended_crc(toc, disc_sum.disc(), plan.fixes) == e.crc;
				else if (guesses.size() == plan.beyond_columns.size()) {
					std::vector<const std::vector<const CtdbGuess*>*> each;
					size_t tries = 1;
					for (const auto& [c, gs] : guesses) {
						each.push_back(&gs);
						tries *= gs.size();
					}
					std::vector<size_t> pick(each.size(), 0);
					for (size_t n = 0; n < tries && tries <= kMostTries && !whole; ++n) {
						std::vector<CtdbFix> all = plan.fixes;
						for (size_t k = 0; k < each.size(); ++k) {
							const std::vector<CtdbFix>& g = (*each[k])[pick[k]]->fixes;
							all.insert(all.end(), g.begin(), g.end());
						}
						if (ctdb_mended_crc(toc, disc_sum.disc(), all) == e.crc) {
							whole = true;
							for (size_t k = 0; k < each.size(); ++k)
								for (const CtdbFix& f : (*each[k])[pick[k]]->fixes) by_track[*unproved_track(f.frame)].push_back(f);
							rr.guessed = true;
						}
						for (size_t k = 0; k < pick.size() && ++pick[k] == each[k]->size(); ++k) pick[k] = 0;
					}
				}
			}
			// Nothing is changed before something shows that the entry is of this pressing and the rip at its place, and
			// that its own answers have not brought about: at another place the parity "puts right" whatever is silent but
			// for a word or two, and the sums then agree, since what it makes of the rip is what the entry holds
			// (AnEntryOfAnotherPressingChangesNothingOfAQuietDisc). What shows it is music: a track whose sum is the
			// entry's as it was read, or one proven once it is put right by what the answers left alone in it, both told
			// from the same music some samples on (ctdb_tells_place). The drive's offset being known does not show it:
			// the entry may be another pressing's.
			// Mended but not proven is written only where what could not be reached explains it, and then only what the
			// parity itself checked (CtdbFix::checked).
			const bool unreached = !plan.beyond_columns.empty() || !wrong_columns.empty() || plan.unchecked > 0;
			const auto as_entry = [&](size_t audio_index, uint32_t sum) { return audio_index < e.tracks.size() && e.tracks[audio_index] != 0 && e.tracks[audio_index] == sum; };
			bool in_place = false;
			for (size_t i = 0; i < audio.size(); ++i) in_place = in_place || (tells_place[i] && as_entry(i, disc_sum.track(i)));
			// What the reading did not doubt came alike each time: that is not given up for one other rip's word.
			std::set<int64_t> doubted;
			for (const CtdbDoubt& v : doubtful) doubted.insert(v.word);
			const auto undoubted = [&](const CtdbFix& f) { return !doubted.count(f.frame * 2 + f.channel); };
			constexpr int kEnoughRips = 2, kWitnesses = 16;
			size_t mended = 0, unproven = 0;
			// First a look at what would be proven, then that is written, then the rest.
			std::set<size_t> not_proven_yet, one_word;
			enum class Pass { Look, Proven, Rest };
			const auto mend = [&](const Pass pass) {
				const bool the_rest = pass == Pass::Rest;
				for (const auto& [i, kept] : unproved.kept()) {
					if ((the_rest && !not_proven_yet.count(i)) || (pass == Pass::Look && in_place)) continue;
					RipTrack& t = report.tracks[i];
					std::vector<CtdbFix> fixes = by_track.count(i) ? by_track.at(i) : std::vector<CtdbFix>();
					if (the_rest) std::erase_if(fixes, [&](const CtdbFix& f) { return !f.checked || (e.confidence < kEnoughRips && undoubted(f)); });
					std::sort(fixes.begin(), fixes.end(), [](const CtdbFix& a, const CtdbFix& b) { return a.frame != b.frame ? a.frame < b.frame : a.channel < b.channel; });
					const int64_t from = (int64_t)t.start * kCdSectorFrames;
					auto in_track = [&](const std::vector<CtdbFix>& all) {
						std::vector<CtdbFix> out;
						for (const CtdbFix& f : all)
							if (f.frame >= from && f.frame < (int64_t)t.end * kCdSectorFrames) out.push_back(f);
						return out;
					};
					// What each guess would change in this track, each way once.
					std::vector<std::vector<std::vector<CtdbFix>>> ways;
					if (!whole && !the_rest)
						for (const auto& [c, gs] : guesses) {
							std::vector<std::vector<CtdbFix>> w{{}};
							for (const CtdbGuess* g : gs) {
								std::vector<CtdbFix> here = in_track(g->fixes);
								const bool again = std::any_of(w.begin(), w.end(), [&](const std::vector<CtdbFix>& x) {
									return std::equal(x.begin(), x.end(), here.begin(), here.end(), [](const CtdbFix& a, const CtdbFix& b) { return a.frame == b.frame && a.channel == b.channel && a.error == b.error; });
								});
								if (!again) w.push_back(std::move(here));
							}
							if (w.size() > 1) ways.push_back(std::move(w));
						}
					if (fixes.empty() && ways.empty()) continue;
					std::vector<uint8_t> s = unproved.get(i);
					auto flip = [&](const std::vector<CtdbFix>& fs) {
						for (const CtdbFix& f : fs) {
							const size_t at = (size_t)(f.frame - from) * 4 + (size_t)f.channel * 2;
							s[at] ^= (uint8_t)(f.error & 0xff);
							s[at + 1] ^= (uint8_t)(f.error >> 8);
						}
					};
					flip(fixes);
					const size_t audio_index = (size_t)(std::find_if(audio.begin(), audio.end(), [&](const CdAudioTrack& a) { return a.number == t.number; }) - audio.begin());
					AccurateRipCrc ar;
					AccurateRipMatch ar_match;
					int ctdb_confidence = 0;
					auto sums = [&] {
						ar = accuraterip_crc(s.data(), (int64_t)s.size() / 4, audio_index == 0, audio_index + 1 == audio.size());
						ar_match = accuraterip_match(pressings, audio_index, ar);
						CtdbSum own(toc);
						own.add(from, s.data(), s.size() / 4);
						ctdb_confidence = ctdb_track_confidence(report.ctdb.entries, audio_index, own.track(audio_index));
						return ar_match.accurate() || ctdb_confidence > 0;
					};
					bool proven = false;
					int64_t guessed = 0;
					std::vector<CtdbFix> made_guesses;
					auto prove = [&] {
						proven = sums();
						// Where the parity's fixes do not do it: with each guess (or two) as well.
						size_t tries = 1;
						for (const auto& w : ways) tries *= w.size();
						std::vector<size_t> pick(ways.size(), 0);
						for (size_t n = 1; n < tries && tries <= kMostTries && !proven && !whole; ++n) {
							for (size_t k = 0; k < pick.size() && ++pick[k] == ways[k].size(); ++k) pick[k] = 0;
							made_guesses.clear();
							for (size_t k = 0; k < ways.size(); ++k) {
								flip(ways[k][pick[k]]);
								made_guesses.insert(made_guesses.end(), ways[k][pick[k]].begin(), ways[k][pick[k]].end());
							}
							proven = sums();
							if (!proven)
								for (size_t k = 0; k < ways.size(); ++k) flip(ways[k][pick[k]]);
						}
						if (!proven) made_guesses.clear();
						guessed = (int64_t)made_guesses.size();
					};
					if (the_rest) sums();             // (of what the file then holds)
					else prove();
					// Not so: without those the parity could not check, which may be what is wrong.
					std::vector<CtdbFix> unchecked;
					std::copy_if(fixes.begin(), fixes.end(), std::back_inserter(unchecked), [](const CtdbFix& f) { return !f.checked; });
					if (!whole && !proven && !the_rest && !unchecked.empty()) {
						flip(unchecked);
						std::erase_if(fixes, [](const CtdbFix& f) { return !f.checked; });
						if (!fixes.empty() || !ways.empty()) prove();
					}
					if (!whole && !proven && !the_rest) {
						if (!fixes.empty() && unreached) not_proven_yet.insert(i);
						else if (t.mending.empty()) t.mending = "the parity's fixes in it did not make its sums the databases'";
						continue;
					}
					if (!the_rest) {
						std::vector<CtdbFix> made = fixes;
						made.insert(made.end(), made_guesses.begin(), made_guesses.end());
						if (std::max({ctdb_confidence, ar_match.accurate() ? ar_match.confidence : 0, whole ? e.confidence : 0}) < kEnoughRips && std::any_of(made.begin(), made.end(), undoubted)) one_word.insert(i);
						if (pass == Pass::Look) {
							const auto [covered, end] = disc_sum.covers(audio_index);
							const int64_t a = std::max(covered, from), b = std::min(end, from + (int64_t)s.size() / 4);
							std::vector<int64_t> changed;
							for (const CtdbFix& f : made) changed.push_back(f.frame - a);
							in_place = in_place || (b > a && ctdb_tells_place(s.data() + (a - from) * 4, (size_t)(b - a), changed, kWitnesses));
							continue;
						}
						if (one_word.count(i)) {
							t.mending = "one other rip alone has it otherwise than it was read here, each time alike: left as it was read";
							continue;
						}
					}
					const RipTrack as_read = t;
					t.ar = ar;
					t.ar_match = ar_match;
					t.ctdb_confidence = ctdb_confidence;
					t.test_crc = crc32_of(s.data(), s.size());
					t.peak = peak_of(s);
					t.repaired = (int64_t)fixes.size() + guessed;
					// What is proved now is so as far as the sums reach: beyond, what was not read twice for certain is as doubtful
					// as what the drive never gave for certain.
					const auto proof = proof_of(audio_index, ar_match.accurate(), whole || ctdb_confidence > 0);
					if (whole || proven)
						std::erase_if(t.unconfirmed, [&](int32_t lsn) {
							const int64_t f = (int64_t)lsn * kCdSectorFrames - traits.offset, a = std::max(f, from), b = std::min(f + kCdSectorFrames, (int64_t)t.end * kCdSectorFrames);
							return a >= b || (a >= proof.first && b <= proof.second);
						});
					const bool ends = (whole || proven) && (doubts_outside(t, proof) || !t.unconfirmed.empty());
					if ((whole || proven) && !ends) {
						t.mending.clear();
						t.verdict = RipVerdict::Repaired;
					} else {
						if (ends) t.mending = "the databases prove the rest of it, but none covers the sectors at the end of the disc that were not read for certain";
						else if (t.mending.empty()) t.mending = "the parity's fixes in it did not make its sums the databases'";
						t.verdict = RipVerdict::Mended;
					}
					try {
						Writer w{options.as, options.kbps, {}, {}, {}, {}, {}};
						w.open(t.file);
						w.write(s);
						w.close(tags_for(t), have_picture ? &picture : nullptr, &written[t.file]);
					} catch (...) {
						t = as_read;                      // which is what its file still holds
						throw;
					}
					if (t.verdict == RipVerdict::Repaired) {
						rr.samples += t.repaired;
						if (guessed > 0) rr.guessed = true;
						++mended;
					} else {
						rr.unproven += t.repaired;
						++unproven;
					}
				}
			};
			try {
				if (!in_place) mend(Pass::Look);
				if (in_place) {
					mend(Pass::Proven);
					mend(Pass::Rest);
				} else {
					for (const auto& [i, kept] : unproved.kept())
						if (by_track.count(i) || !guesses.empty())
							report.tracks[i].mending = "no track of the rip is as the entry has it but by what its parity would change, so nothing shows that the entry is of this pressing: left as it was read";
				}
			} catch (const std::exception& x) {
				report.problem = x.what();
			}
			auto samples_in = [](int64_t n, size_t tracks) {
				return std::to_string(n) + (n == 1 ? " sample" : " samples") + " put right in " + std::to_string(tracks) + (tracks == 1 ? " track" : " tracks");
			};
			const std::string told = plan.erased > 0 ? ", told where to look by " + std::to_string(plan.erased) + (plan.erased == 1 ? " sample" : " samples") + " the reading had doubted" : std::string();
			const std::string put_right = samples_in(rr.samples, mended) + told;
			const std::string not_proven = unproven > 0 ? "; " + samples_in(rr.unproven, unproven) + " that could not be proven, written so and marked in the log" : std::string();
			const std::string guess_words = rr.guessed ? " (where the parity could not check what it said, the databases did)" : "";
			if (!report.problem.empty()) {
				rr.said = "a track put right could not be written: " + report.problem + (mended > 0 ? "; before it, " + put_right : std::string());
			} else if (whole && mended > 0 && one_word.empty()) {
				rr.done = true;
				disc_known(e.crc);
				rr.said = put_right + guess_words + "; the disc's CRC agrees with the entry's (confidence " + std::to_string(e.confidence) + ")";
			} else {
				// Why the disc as a whole could not be.
				// (An entry of another pressing has something wrong in every column.)
				const std::string most = plan.beyond > kCtdbStrideWords / 2 ? ", most of them: its entry is of another pressing, or much of the disc was read wrongly" : "";
				std::string why = !plan.ok ? plan.why + most
				                  : whole && !in_place ? "nothing shows that its entry is of this pressing, since no track of the rip is as the entry has it but by what its parity would change"
				                  : whole ? "one other rip alone has it otherwise than it was read here, each time alike"
				                  : plan.fixes.empty() ? "its parity finds nothing wrong, though the disc's CRC is another (another pressing?)"
				                  : !wrong_columns.empty() ? "its parity would change a track the databases prove right, in " + std::to_string(wrong_columns.size()) + " of its columns"
				                                           : "what its parity would put right does not give the disc's CRC";
				if (mended > 0 || unproven > 0) {
					rr.done = true;
					rr.said = (mended > 0 ? put_right + guess_words + ", each then proven by AccurateRip or the CUETools database by itself" : "nothing proven" + told) + not_proven + "; the whole disc could not be: " + why;
				} else rr.said = why;
			}
		}
	}

	report.cue = rip_cue_sheet(names, report, options, mcn);
	clock_stage(at.stage);
	report.seconds_in_all = drive.clock() - began;
	report.log = rip_log(drive, names, report, options, mcn, subchannel, going);
	try {
		if (report.problem.empty() && going) report.files.push_back(text_file((folder / (stem + ".cue")).generic_string(), report.cue));
		report.files.push_back(text_file((folder / (stem + ".log")).generic_string(), report.log, &taken.mark()));
	} catch (const std::exception& e) {
		if (report.problem.empty()) report.problem = e.what();
	}
	if (!going && report.problem.empty()) report.problem = "stopped";
	report.ok = report.problem.empty();
	traits.slow_gave.clear();              // (of this disc)
	return report;
}

std::string rip_cue_sheet(const RipNames& names, const RipReport& report, const RipOptions& options, const std::string& mcn) {
	std::string cue;
	if (!names.genre.empty()) cue += "REM GENRE " + quoted(names.genre) + "\n";
	if (!names.date.empty()) cue += "REM DATE " + names.date + "\n";
	char id[16];
	std::snprintf(id, sizeof id, "%08X", report.ar_id.cddb);
	cue += std::string("REM DISCID ") + id + "\n";
	cue += "REM COMMENT " + quoted("Arietta " + arietta_release()) + "\n";
	if (names.discs > 1) cue += "REM DISCNUMBER " + std::to_string(std::max(names.disc, 1)) + "\nREM TOTALDISCS " + std::to_string(names.discs) + "\n";
	if (!mcn.empty()) cue += "CATALOG " + mcn + "\n";
	cue += "PERFORMER " + quoted(names.album_artist) + "\n";
	cue += "TITLE " + quoted(names.album) + "\n";
	auto file_line = [](const std::string& path) { return "FILE " + quoted(fs::path(path).filename().string()) + " WAVE\n"; };
	auto track_lines = [&](const RipTrack& t) {
		char head[32];
		std::snprintf(head, sizeof head, "  TRACK %02d AUDIO\n", t.number);
		std::string out = head;
		if (!t.title.empty()) out += "    TITLE " + quoted(t.title) + "\n";
		if (!t.artist.empty()) out += "    PERFORMER " + quoted(t.artist) + "\n";
		if (!t.isrc.empty()) out += "    ISRC " + t.isrc + "\n";
		if (t.preemphasis) out += "    FLAGS PRE\n";
		return out;
	};
	const RipTrack* hidden = nullptr;
	for (const RipTrack& t : report.tracks)
		if (t.number == 0) hidden = &t;
	if (options.one_file) {
		// One file from the first sector read: LSN 0 with music hidden before track 1, else track 1's start.
		int32_t file_start = 0;
		for (const RipTrack& t : report.tracks)
			if (t.number >= 1) {
				file_start = hidden ? 0 : t.start;
				break;
			}
		if (!report.tracks.empty()) cue += file_line(report.tracks.front().file);
		for (const RipTrack& t : report.tracks) {
			if (t.number == 0) continue;
			cue += track_lines(t);
			const int32_t index0 = t.start - t.pause;
			if (t.pause > 0 && index0 >= file_start) cue += "    INDEX 00 " + msf(index0 - file_start) + "\n";
			cue += "    INDEX 01 " + msf(t.start - file_start) + "\n";
		}
		return cue;
	}
	// A file per track, the pause before a track at the end of the file before it.
	const RipTrack* before = hidden;
	for (const RipTrack& t : report.tracks) {
		if (t.number == 0) continue;
		const int32_t index0 = t.start - t.pause;
		if (before && t.pause > 0 && index0 >= before->start) {
			if (before == hidden) cue += file_line(hidden->file);
			cue += track_lines(t);
			cue += "    INDEX 00 " + msf(index0 - before->start) + "\n";
			cue += file_line(t.file);
		} else {
			cue += file_line(t.file);
			cue += track_lines(t);
		}
		cue += "    INDEX 01 00:00:00\n";
		before = &t;
	}
	return cue;
}

std::string rip_log(RipDrive& drive, const RipNames& names, const RipReport& report, const RipOptions& options, const std::string& mcn, bool subchannel,
                    bool finished) {
	const DriveTraits& tr = report.traits;
	std::string log;
	log += "Arietta " + arietta_version() + ": a secure rip, " + now_text() + "\n";
	for (const std::string& line : system_lines()) log += line + "\n";
	log += "\n";
	log += (names.album_artist.empty() ? std::string("Unknown artist") : names.album_artist) + " / " + (names.album.empty() ? std::string("Unknown album") : names.album) + "\n\n";
	if (!report.folder_meant.empty())   // (the folders' own names: a log is handed on, a path names the computer's user)
		log += "Folder: \"" + fs::path(report.folder).filename().generic_string() + "\", since \"" + fs::path(report.folder_meant).filename().generic_string() +
		       "\" holds files of the same names, which a rip never replaces\n";
	log += "Drive: " + (drive.identity().name().empty() ? drive.device() : drive.identity().name()) + "\n";
	if (const std::string way = drive.reached(); !way.empty()) log += "Reached through: " + way + "\n";
	char offset[32];
	std::snprintf(offset, sizeof offset, "%+d", tr.offset);
	log += std::string("Read offset correction: ") + offset + " samples, " +
	       (!tr.offset_from.empty() ? tr.offset_from : tr.offset_known ? std::string("as set") : std::string("not known: the rip cannot be compared with others'")) + "\n";
	if (!report.offset_said.empty()) log += "  " + report.offset_said + "\n";
	const auto reads = [](bool does, bool sure, bool music) { return does ? "yes" : sure || music ? "no" : "not known (data lies there on this disc)"; };
	const bool begins = drive.toc().tracks.empty() || drive.toc().tracks.front().audio, ends = drive.toc().tracks.empty() || drive.toc().tracks.back().audio;
	log += std::string("Reads before the program: ") + reads(tr.before_zero, tr.before_zero_sure, begins) + "; into the lead-out: " + reads(tr.past_end, tr.past_end_sure, ends) + "\n";
	log += "Cache: " + (!tr.caches ? std::string("none (measured)") : tr.cache_sectors > 0 ? "keeps about " + std::to_string(tr.cache_sectors) + " sectors" : std::string("its size was not measured")) + "; ";
	if (tr.emptyings > 0) log += "to be emptied " + std::to_string(tr.emptyings) + (tr.emptyings == 1 ? " time" : " times") + " by reading elsewhere, " + std::to_string(tr.elsewhere) + " sectors in all; ";
	log += "a second reading counts only where the drive's clock shows that the first was forgotten\n";
	{
		auto times = [](int kbs) {
			char text[48];
			std::snprintf(text, sizeof text, "%.1fx (%d kB/s)", kbs / 176.4, kbs);
			return std::string(text);
		};
		const RipDrive::Speeds& was = report.speed_was;
		const RipDrive::Speeds& now = report.speed;
		if (now.now > 0 || was.now > 0)
			log += "Speed: set to the drive's highest for the rip: " + (now.now > 0 ? times(now.now) : std::string("not said")) +
			       (now.top > 0 ? ", of at most " + times(now.top) : std::string()) +
			       (was.now > 0 && was.now != now.now ? "; it was at " + times(was.now) : std::string()) + "\n";
		else log += "Speed: set to the drive's highest for the rip (the drive does not say its speed)\n";
	}
	{
		const std::string was = tr.changes.empty() ? tr.way.words() : "changed during this rip (below), at its end: " + tr.way.words();
		char pace[80] = "";
		if (tr.pace > 0 && tr.changes.empty()) std::snprintf(pace, sizeof pace, " (%.1f times the music's pace when it was tried)", tr.pace);
		log += "Way of reading: " + was + pace + (tr.tried ? "" : "; not tried beforehand") + "\n";
		if (!tr.tried_words.empty()) log += "Ways tried on this drive: " + tr.tried_words + "\n";
		for (const std::string& c : tr.changes) log += "Changed " + c + "\n";
	}
	log += std::string("Error pointers (C2): ") + (tr.c2 && tr.way.c2 ? "given, used to find doubtful sectors, never as proof" : "not given") + "\n";
	int skew = 0;
	log += std::string("Sub-channel with the audio: ") +
	       (tr.q && drive.q_with_audio(skew) ? (tr.q_slow ? "given, but it slows this drive: asked for at second readings and wherever the pointers tell of damage, so that a sector given from another place there is not counted"
	                                                      : "given, so a sector the drive gives from another place is not counted")
	                                         : "not given") + "\n";
	log += "Reading: each track once; read again with the cache emptied wherever AccurateRip or the CUETools database do not prove it" +
	       std::string(options.always_test ? " (here: every track, whatever they say)" : "") + "; a sector that came two ways read up to " +
	       std::to_string(options.reading.most_rereads) + " times more until each of its samples came one way " + std::to_string(options.reading.agree) + " times\n";
	if (report.read_once_from >= 0)
		log += "Read once, as chosen, from " + std::string(report.read_once_from == 0 ? "the music before track 1" : "track " + std::to_string(report.read_once_from)) +
		       " on where no database proves a track: only the sectors the drive flagged, could not give, gave from another place, or in which the music broke off into "
		       "silence were read again; a sector the drive gives wrongly without saying so is not found that way\n";
	log += "Output: " + std::string(encode_kind(options.as).name) + (options.one_file ? ", the disc as one file with a cue sheet" : ", a file per track, the pause before a track at the end of the one before") + "\n\n";

	const CdToc& toc = drive.toc();
	log += "Table of contents\n";
	log += "  Track |  Start     |  Length    | Start sector | End sector\n";
	for (const CdTocTrack& t : toc.tracks) {
		int32_t end = toc.leadout;
		for (const CdTocTrack& u : toc.tracks)
			if (u.start > t.start) {
				end = u.start;
				break;
			}
		char line[128];
		std::snprintf(line, sizeof line, "  %5d | %10s | %10s | %12d | %10d%s\n", t.number, clock_text((int64_t)t.start * kCdSectorFrames).c_str(),
		              clock_text((int64_t)(end - t.start) * kCdSectorFrames).c_str(), t.start, end - 1, t.audio ? "" : "  (data)");
		log += line;
	}
	log += "\nAccurateRip: disc " + report.ar_id.text() + ", " + (report.ar_said.empty() ? std::string("not asked") : report.ar_said) + "\n";
	log += "CUETools database: " + (report.ctdb.said.empty() ? std::string("not asked") : report.ctdb.said) + "\n";
	if (!mcn.empty()) log += "Catalogue number (MCN): " + mcn + "\n";
	if (!subchannel) log += "The drive gives no sub-channel: the pauses before the tracks are not known, each track is taken from its start\n";
	else if (!report.pauses_unknown.empty()) {
		std::string which;
		for (size_t i = 0; i < report.pauses_unknown.size(); ++i)
			which += (i == 0 ? "" : i + 1 == report.pauses_unknown.size() ? " and " : ", ") + std::to_string(report.pauses_unknown[i]);
		log += std::string("The sub-channel could not be read around the start of track") + (report.pauses_unknown.size() == 1 ? " " : "s ") + which +
		       " (damage there): " + (report.pauses_unknown.size() == 1 ? "its pause is" : "their pauses are") + " taken as far as it was found, or as none\n";
	}
	if (report.pregap_unread > 0)
		log += std::to_string(report.pregap_unread) + " of the " + std::to_string(report.pregap_sectors) +
		       " sectors before track 1 could not be read and the others are silent: if music is hidden there, it is not in this rip\n";
	log += "\n";

	int accurate = 0, agreed = 0, once = 0, doubtful = 0, repaired = 0, mended = 0;
	for (const RipTrack& t : report.tracks) {
		log += t.number == 0 ? std::string("Music before track 1 (hidden in its pause)") : "Track " + std::to_string(t.number);
		if (!t.title.empty()) log += ": " + t.title;
		log += "\n";
		log += "  File: " + fs::path(t.file).filename().string() + "\n";
		log += "  From " + msf(t.start) + " (sector " + std::to_string(t.start) + "), " + clock_text((int64_t)(t.end - t.start) * kCdSectorFrames) + " long\n";
		if (t.number >= 2 && t.pause > 0) log += "  Pause before it: " + clock_text((int64_t)t.pause * kCdSectorFrames) + "\n";
		if (!t.isrc.empty()) log += "  ISRC: " + t.isrc + "\n";
		if (t.stalls > 0)
			log += "  The drive stalled " + std::to_string(t.stalls) + (t.stalls == 1 ? " time" : " times") +
			       ": it took seconds over a read and refused it, or gave nothing but silence without saying so; read again at once\n";
		for (const std::string& c : t.changes) log += "  Read otherwise, " + c + "\n";
		if (t.preemphasis) log += "  Mastered with pre-emphasis (said in the cue sheet)\n";
		char peak[32];
		std::snprintf(peak, sizeof peak, "%.1f %%", t.peak * 100);
		log += std::string("  Peak: ") + peak + "\n";
		log += "  CRC32 of the first reading: " + hex(t.copy_crc) + "\n";
		if (t.tested || t.test_crc != t.copy_crc) log += "  CRC32 as kept, after reading again: " + hex(t.test_crc) + (t.test_crc == t.copy_crc ? " (the same)" : " (the first reading was mended)") + "\n";
		if (t.number >= 1) {
			log += "  AccurateRip v1 " + hex(t.ar.v1) + ", v2 " + hex(t.ar.v2) + ": ";
			if (!t.ar_match.asked) log += "no entry for this track";
			else if (t.ar_match.accurate())
				log += "accurate (" + std::string(t.ar_match.v2 ? "v2" : "v1") + ", confidence " + std::to_string(t.ar_match.confidence) + " of " + std::to_string(t.ar_match.total) + ")";
			else log += "not among the " + std::to_string(t.ar_match.total) + " rips in the database";
			if (!t.ar_match.accurate() && t.ar_pressing)
				log += "; it has rips of this very pressing (their sector 450 is as read here), so something in the track as read is wrong";
			log += "\n";
			log += "  CUETools database: " + (t.ctdb_confidence > 0 ? "accurate (confidence " + std::to_string(t.ctdb_confidence) + ")" : report.ctdb.entries.empty() ? std::string("no entry") : std::string("not among its entries")) + "\n";
		}
		if (t.silent_frames > 0) log += "  " + std::to_string(t.silent_frames) + " frames the drive does not read (around the program) given as silence\n";
		int read_again = 0;
		for (const Suspect& s : t.suspects) {
			++read_again;
			const std::string what = s.ways == 0 ? (s.misplaced > 0 && !s.failed ? "the drive gave another place's audio for it" : "the drive could not give it")
			                         : s.failed  ? s.slow > 0 ? "the drive took seconds over it at times, and gave nothing" : "the drive could not give it at times"
			                         : s.flagged ? "the drive flagged it"
			                         : s.ways == 1 && s.misplaced > 0 ? "the drive gave another place's audio for it at times"
			                         : s.ways == 1 && s.dead          ? "the music broke off into silence in it"
			                         : s.ways == 1 && !s.settled && s.slow > 0 ? "the drive took seconds over it, so what it gave proves nothing"
			                         : s.ways == 1 && !s.settled      ? "no reading told that it came from its place"
			                                                          : "it came two ways";
			const int64_t place = std::max<int64_t>(0, (int64_t)s.lsn * kCdSectorFrames - tr.offset - (int64_t)t.start * kCdSectorFrames);
			std::string end;
			const std::string unsure = std::to_string(s.unsure) + (s.unsure == 1 ? " sample" : " samples");
			if (s.settled && s.pieced) end = std::to_string(s.ways) + " ways, every sample one way at least " + std::to_string(options.reading.agree) + " times: put together from those";
			else if (s.settled && s.ways == 1 && s.dead) end = "silence each time: most likely the drive's, in place of what it could not read";
			else if (s.settled && s.ways == 1 && s.agreed > 0 && !s.clean) end = "the same way each time, every sample unflagged at some read";
			else if (s.settled) end = std::to_string(s.agreed) + " alike";
			else if (s.ways == 0) end = "never given: silence";
			else if (s.ways == 1 && !s.flagged) end = "the same way each time: kept as the drive gave it";
			else if (s.ways == 1) end = "the same way each time, " + unsure + " flagged at every read: kept as the drive gave it";
			else end = std::to_string(s.ways) + " ways, " + unsure + " never settled: put together from the most frequent values";
			if (s.muted > 0)
				end += "; at " + std::to_string(s.muted) + (s.muted == 1 ? " read" : " reads") + " the drive gave silence for part of it, not counted";
			if (s.misplaced > 0)
				end += "; at " + std::to_string(s.misplaced) + (s.misplaced == 1 ? " read" : " reads") + " the drive gave another place's audio, not counted";
			log += "  Sector " + std::to_string(s.lsn) + " (at " + clock_text(place) + "): " + what + "; read " + std::to_string(s.reads) + " times, " + end + "\n";
		}
		if (const size_t n = t.unconfirmed.size(); n > 0) {
			const std::string first = std::to_string(t.unconfirmed.front()), last = std::to_string(t.unconfirmed.back());
			const bool in_a_row = (size_t)(t.unconfirmed.back() - t.unconfirmed.front()) + 1 == n;
			log += "  " + std::to_string(n) + (n == 1 ? " sector (" + first : " sectors (" + (n == 2 ? first + " and " : in_a_row ? first + " to " : "from " + first + " on, the last ") + last) + ")" + (t.ar_match.accurate() || t.ctdb_confidence > 0 ? " that no database covers" : "") +
			       " read once for certain: the second reading was the same, and may have come from the drive's memory, which this disc is too short to empty\n";
		}
		else if (!t.tested || t.sectors_tested == 0) log += "  Read once\n";
		else if (t.sectors_tested < t.sectors)
			log += "  Read once; the " + std::to_string(t.sectors_tested) + " sectors no database covers read twice" + (read_again == 0 ? ", alike" : "") + "\n";
		else if (read_again == 0) log += "  Read twice, alike\n";
		if (t.repaired > 0) log += "  " + std::to_string(t.repaired) + (t.repaired == 1 ? " sample" : " samples") + " put right with the CUETools database's parity" +
		                           (t.verdict == RipVerdict::Mended ? ", not proven: " + t.mending : std::string()) + "\n";
		else if (!t.mending.empty()) log += "  Not mended with the CUETools database's parity: " + t.mending + "\n";
		if (t.seconds > 0) {
			char pace[64];
			std::snprintf(pace, sizeof pace, " (%.1f times the music's pace)", (double)(t.end - t.start) * kCdSectorFrames / kCdRate / t.seconds);
			log += "  Read in " + duration_text(t.seconds) + pace + "\n";
		}
		const bool but_for_ends = t.verdict == RipVerdict::ReadOnce && (t.ar_match.accurate() || t.ctdb_confidence > 0);
		log += "  Result: " + (but_for_ends ? std::string("proved by the databases, but for the sectors read once for certain") : verdict_words(t.verdict)) + "\n\n";
		accurate += t.verdict == RipVerdict::Accurate;
		repaired += t.verdict == RipVerdict::Repaired;
		agreed += t.verdict == RipVerdict::Agreed;
		once += t.verdict == RipVerdict::ReadOnce;
		doubtful += t.verdict == RipVerdict::Doubtful;
		mended += t.verdict == RipVerdict::Mended;
	}
	log += "Summary\n";
	if (!finished) log += "  The rip was stopped before its end.\n";
	if (!report.problem.empty()) log += "  It failed: " + report.problem + "\n";
	const int n = (int)report.tracks.size();
	log += "  " + std::to_string(accurate) + " of " + std::to_string(n) + " tracks accurate";
	if (repaired) log += ", " + std::to_string(repaired) + " repaired";
	if (agreed) log += ", " + std::to_string(agreed) + " read twice alike";
	if (once) log += ", " + std::to_string(once) + " read once";
	if (mended) log += ", " + std::to_string(mended) + " mended but not proven";
	if (doubtful) log += ", " + std::to_string(doubtful) + " doubtful";
	log += "\n";
	if (report.repair.tried) log += std::string("  Mending with the CUETools database's parity: ") + (report.repair.done ? "" : "not done, ") + report.repair.said + "\n";
	if (report.ctdb.matched >= 0) log += "  The whole disc is in the CUETools database (confidence " + std::to_string(report.ctdb.confidence) + " of " + std::to_string(report.ctdb.total) + ")\n";
	else if (!report.ctdb.entries.empty()) log += "  The whole disc is not among the CUETools database's entries\n";
	if (report.seconds_in_all > 0) {
		static const char* const stage_words[] = {"the disc's table and pauses", "asking AccurateRip", "asking the CUETools database", "finding the offset", "the tracks' codes (ISRC)", "the first reading",
		                                          "checking the ends", "reading again", "sectors read again until they agreed", "mending"};
		static_assert(std::size(stage_words) == std::tuple_size_v<decltype(report.seconds)>);
		log += "  Time: " + duration_text(report.seconds_in_all) + " in all";
		bool any = false;
		for (size_t i = 0; i < report.seconds.size(); ++i)
			if (report.seconds[i] >= 0.5) {
				log += std::string(any ? ", " : ": ") + stage_words[i] + " " + duration_text(report.seconds[i]);
				any = true;
			}
		log += "\n";
	}
	log += doubtful == 0 && mended == 0 && finished && report.problem.empty() ? "  No errors\n" : "  There were errors\n";
	return log;
}

}  // namespace arietta
