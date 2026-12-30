// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/convert.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>

#include <fileref.h>
#include <mpegfile.h>
#include <tpropertymap.h>
#include <tvariant.h>
#include <wavfile.h>

#include "engine/device_caps.h"
#include "engine/file_swap.h"
#include "engine/m3u.h"
#include "engine/numbers.h"
#include "engine/processor.h"
#include "engine/version.h"
#include "library/checked_stream.h"
#include "library/convert_folder.h"
#include "library/cover.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/tags.h"
#include "library/text.h"
#include "library/walk.h"

namespace arietta {

namespace fs = std::filesystem;

uint32_t rate_for(uint32_t rate, uint32_t ceiling, const std::vector<uint32_t>& allowed) {
	const auto fits = [&](uint32_t r) { return r <= ceiling && (allowed.empty() || std::find(allowed.begin(), allowed.end(), r) != allowed.end()); };
	if (fits(rate)) return rate;
	for (uint32_t r = rate; r % 2 == 0 && r / 2 >= 8000;) {
		r /= 2;
		if (fits(r)) return r;
	}
	if (allowed.empty()) return std::min(rate, ceiling);
	uint32_t best = 0;
	for (const uint32_t r : allowed)
		if (r <= ceiling) best = std::max(best, r);
	return best != 0 ? best : allowed.front();
}

namespace {

// What the stages make of the music: the shape the encoder is given.
struct Target {
	uint32_t rate = 0;
	uint32_t channels = 0;
	unsigned bits = 0;                 // lossless only
	uint32_t dsd_rate = 0;             // the rate DSD is made into PCM at
};

uint32_t ceiling_of(const ConvertOptions& o) {
	if (o.highest_rate > 0) return o.highest_rate;
	return encode_kind(o.as).lossless ? UINT32_MAX : 48000;
}

Target target_of(const AudioFormat& music, const ConvertOptions& o) {
	const EncodeKind& kind = encode_kind(o.as);
	Target t;
	t.channels = music.channels;
	if (t.channels > kind.most_channels || (o.stereo && t.channels > 2)) t.channels = 2;
	const uint32_t ceiling = ceiling_of(o);
	uint32_t rate = music.rate;
	const bool dsd = music.kind == SampleKind::DSD;
	if (dsd) {
		// A 32nd of the DSD rate (88.2 kHz from DSD64): everything below 40 kHz, which is where DSD's
		// noise begins to rise. Halved further for a lower ceiling, as far as 44.1 kHz.
		t.dsd_rate = music.rate / 32;
		while (t.dsd_rate % 2 == 0 && t.dsd_rate / 2 >= 44100 && (t.dsd_rate > 176400 || t.dsd_rate > ceiling)) t.dsd_rate /= 2;
		rate = t.dsd_rate;
	}
	t.rate = rate_for(rate, ceiling, encode_rates(o.as));
	if (kind.lossless) {
		// Whatever a stage has worked on is float, which keeps more than 24 bits: 24 then.
		const bool worked = dsd || music.pcm == PcmFormat::F32 || t.channels != music.channels || t.rate != rate;
		const unsigned have = worked ? 24 : significant_bits(music);
		const unsigned want = o.bits > 0 ? std::min(o.bits, kind.most_bits) : kind.most_bits;
		t.bits = std::min(have, want);
	}
	return t;
}

// The stages from the music to the target, in the player's order; null where nothing is to be done.
// Throws with the reason where the music cannot be brought there.
std::unique_ptr<Processor> stages_for(const AudioFormat& in, const Target& t, bool emphasised, bool lossless) {
	std::unique_ptr<Processor> chain;
	AudioFormat at = in;
	const auto add = [&](std::unique_ptr<Processor> stage, const char* what) {
		if (!stage) throw std::runtime_error(std::string("the audio cannot be ") + what);
		at = stage->output_format();
		chain = make_chain(std::move(chain), std::move(stage));
		if (!chain) throw std::runtime_error("the stages do not fit together");
	};
	if (in.kind == SampleKind::DSD) add(make_dsd_to_pcm(in, t.dsd_rate), "made into PCM");
	if (in.kind != SampleKind::PCM && in.kind != SampleKind::DSD) throw std::runtime_error("only PCM and DSD can be converted");
	if (emphasised) {
		// A mark that the converted file would not carry: the treble is set right here.
		if (std::unique_ptr<Processor> d = make_deemphasis(at)) add(std::move(d), "set right for its pre-emphasis");
	}
	if (at.channels > t.channels) add(make_downmixer(at, DeviceLayout{t.channels, default_layout(t.channels)}), "mixed down");
	if (at.channels != t.channels) throw std::runtime_error("the audio changes its channels part way through");
	if (at.rate != t.rate) add(make_resampler(at, t.rate), "resampled");
	if (lossless) {
		if (std::unique_ptr<Processor> w = make_whole_numbers(at, t.bits)) add(std::move(w), "made into whole numbers");
	}
	return chain;
}

// The joins of tracks that run on into each other. The stages make one sample of many: at a track's
// ends they have to see what lies beyond them, or the sound dips there for some milliseconds. And the
// samples of the new rate go on from track to track as those of the old do: where a run of tracks is
// so many frames old at a join, the next track begins with the first new sample from there on, which
// mostly lies between two old ones. So the files one after the other are what the whole run in one
// file would be, to its length.
struct Grid {
	uint64_t up = 1, down = 1;         // `up` frames come out for `down` that go in
	uint64_t step = 1;                 // from every such many frames on a run comes out the same as from its start
	Grid(const AudioFormat& in, uint32_t out_rate) {
		const uint64_t rate = in.kind == SampleKind::DSD ? in.rate / 8 : in.rate, common = std::gcd<uint64_t, uint64_t>(rate, out_rate);
		up = out_rate / common;
		down = rate / common;
		step = down * (in.kind == SampleKind::DSD ? 32 : 1);     // (DSD is halved a few times on its way)
	}
	uint64_t out(uint64_t frames) const { return (frames * up + down - 1) / down; }
};

// The frames of a part of a file, cut as RangeSource cuts it.
uint64_t frames_of_part(const TrackRef& ref, const AudioFormat& format) {
	return (uint64_t)(std::llround(ref.to * format.frame_rate()) - std::llround(std::max(0.0, ref.from) * format.frame_rate()));
}

// The frames of a track, 0 where it cannot be joined to one of this format (another format, a length
// that is not known, a file that cannot be read).
uint64_t frames_like(const TrackRef& ref, const AudioFormat& like, bool emphasised, std::unique_ptr<Source>& source) {
	try {
		source = open_source(ref);
		if (!source->format().same_stream_format(like) || source->emphasised() != emphasised) return 0;
		if (ref.to > ref.from) return frames_of_part(ref, like);
		return (uint64_t)std::llround(std::max(0.0, source->duration()) * like.frame_rate());
	} catch (const std::exception&) {
	}
	return 0;
}

struct RunUp {
	uint64_t before = 0;               // the frames of the run before the track
	std::vector<uint8_t> audio;        // the last of them, which go through the stages ahead of it
};

// A tenth of a second at least is more than any of the stages looks back or ahead.
RunUp run_up(const std::vector<TrackRef>& tracks, const AudioFormat& format, bool emphasised, const Grid& grid) {
	RunUp r;
	std::unique_ptr<Source> last;
	uint64_t length = 0;
	for (auto t = tracks.rbegin(); t != tracks.rend(); ++t) {
		std::unique_ptr<Source> source;
		const uint64_t frames = frames_like(*t, format, emphasised, source);
		if (frames == 0) break;
		if (!last) last = std::move(source), length = frames;
		r.before += frames;
	}
	const uint64_t tenth = (uint64_t)(format.frame_rate() / 10);
	if (r.before == 0) return r;
	const uint64_t from = r.before <= tenth ? 0 : (r.before - tenth) / grid.step * grid.step;
	const size_t frame = format.frame_bytes(), want = (size_t)(r.before - from) * frame;
	std::vector<uint8_t> audio, piece(64 * 1024 / frame * frame);
	try {
		// From somewhat earlier on to its end, wherever the jump lands exactly.
		const double at = ((double)length - (double)(want / frame)) / format.frame_rate() - 0.5;
		if (at <= 0 || last->seek(at))
			for (size_t n; (n = last->read(piece.data(), piece.size())) > 0;) {
				audio.insert(audio.end(), piece.begin(), piece.begin() + (std::ptrdiff_t)n);
				if (audio.size() > 2 * want + piece.size()) audio.erase(audio.begin(), audio.end() - (std::ptrdiff_t)want);
			}
	} catch (const std::exception&) {
		audio.clear();
	}
	// A track shorter than that has silence in front of it here.
	r.audio.assign(want, format.silence_byte());
	const size_t have = std::min(audio.size(), want);
	std::copy(audio.end() - (std::ptrdiff_t)have, audio.end(), r.audio.end() - (std::ptrdiff_t)have);
	return r;
}

std::vector<uint8_t> beginning_of(const TrackRef& ref, const AudioFormat& format, bool emphasised) {
	std::unique_ptr<Source> source;
	if (ref.path.empty() || frames_like(ref, format, emphasised, source) == 0) return {};
	std::vector<uint8_t> audio((size_t)(format.frame_rate() / 10) * format.frame_bytes());
	size_t have = 0;
	try {
		while (have < audio.size()) {
			const size_t n = source->read(audio.data() + have, audio.size() - have);
			if (n == 0) break;
			have += n;
		}
	} catch (const std::exception&) {
	}
	audio.resize(have);
	return audio;
}

std::string upper(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

// The library's fields as the tag keys of a file (TagLib's names), what they make stale, and how they
// are given.
struct Key {
	const char* field;
	const char* key;
	std::vector<const char*> stale;
	enum Kind { Text, Names, Number, Gain } kind;
};

const std::vector<Key>& keys() {
	static const std::vector<Key> all = {
		{"title", "TITLE", {"TITLESORT"}, Key::Text},
		{"artist", "ARTIST", {"ARTISTS", "ARTISTSORT"}, Key::Names},
		{"album", "ALBUM", {"ALBUMSORT"}, Key::Text},
		{"albumartist", "ALBUMARTIST", {"ALBUM ARTIST", "ALBUMARTISTSORT"}, Key::Names},
		{"composer", "COMPOSER", {"COMPOSERSORT"}, Key::Names},
		{"genre", "GENRE", {}, Key::Names},
		{"date", "DATE", {}, Key::Text},
		{"track", "TRACKNUMBER", {}, Key::Number},
		{"disc", "DISCNUMBER", {}, Key::Number},
		{"track_gain", "REPLAYGAIN_TRACK_GAIN", {}, Key::Gain},
		{"track_peak", "REPLAYGAIN_TRACK_PEAK", {}, Key::Gain},
		{"album_gain", "REPLAYGAIN_ALBUM_GAIN", {}, Key::Gain},
		{"album_peak", "REPLAYGAIN_ALBUM_PEAK", {}, Key::Gain},
	};
	return all;
}

std::string joined(const TagLib::StringList& values) {
	std::string out;
	for (const TagLib::String& v : values) out += (out.empty() ? "" : "; ") + v.to8Bit(true);
	return out;
}

// Tags of the old file that say something untrue of the new one: how it was encoded, the old
// encoder's delay, its channel mask, a cue sheet of the whole file, the loudness (given anew).
bool stale_in_a_copy(const std::string& key, bool same_audio) {
	static const std::set<std::string> gone = {"CUESHEET", "ENCODER", "ENCODING", "ENCODERSETTINGS", "ENCODER OPTIONS", "ITUNSMPB", "ITUNNORM",
	                                           "ITUNPGAP", "LENGTH", "WAVEFORMATEXTENSIBLE_CHANNEL_MASK", "COVERART", "COVERARTMIME",
	                                           "METADATA_BLOCK_PICTURE"};
	if (gone.count(key)) return true;
	if (key.rfind("REPLAYGAIN_", 0) == 0 || key.rfind("R128_", 0) == 0) return true;
	// MQA's marks speak of the low bits of the samples, which a lossless copy of the same samples keeps.
	if (key.rfind("MQA", 0) == 0 || key == "ORIGINALSAMPLERATE") return !same_audio;
	return false;
}

int leading_number(const std::string& text) {
	int n = 0;
	size_t i = 0;
	while (i < text.size() && text[i] == ' ') ++i;
	for (; i < text.size() && std::isdigit((unsigned char)text[i]); ++i) n = n * 10 + (text[i] - '0');
	return n;
}

// The tags of the new file: the old file's own (for a whole file), the library's names over them.
TagLib::PropertyMap tags_for(const ConvertTrack& job, EncodeAs as, bool level_kept, bool same_audio) {
	TagLib::PropertyMap map;
	const bool whole = job.ref.subtrack < 0 && job.ref.from <= 0 && job.ref.to <= 0;
	if (whole) {
		TagLib::FileRef source(job.ref.path.c_str(), false);
		if (!source.isNull()) map = source.file()->properties();
	}
	std::vector<TagLib::String> drop;
	for (const auto& [key, values] : map)
		if (stale_in_a_copy(upper(key.to8Bit(true)), same_audio)) drop.push_back(key);
	for (const TagLib::String& key : drop) map.erase(key);

	const bool opus = as == EncodeAs::Opus;
	for (const NameChange& n : job.names) {
		// "?title": the library's reading, for where the file says nothing (a part of a file, a disc
		// image, a name guessed from the folders); "title": the listener's own word, over the file's.
		const bool only_missing = n.field.starts_with('?');
		const std::string field = only_missing ? n.field.substr(1) : n.field;
		const auto k = std::find_if(keys().begin(), keys().end(), [&](const Key& key) { return field == key.field; });
		if (k == keys().end()) continue;
		const TagLib::String key(k->key, TagLib::String::UTF8);
		if (n.value.empty()) {
			// The listener's word that there is none: what the file says is not carried over.
			if (only_missing || k->kind == Key::Gain) continue;
			map.erase(key);
			for (const char* s : k->stale) map.erase(TagLib::String(s, TagLib::String::UTF8));
			continue;
		}
		const auto there = map.find(key);
		if (only_missing && there != map.end() && !there->second.isEmpty() && !there->second.front().isEmpty()) continue;
		switch (k->kind) {
		case Key::Text:
		case Key::Names: {
			if (there != map.end() && joined(there->second) == n.value) break;     // as the file has it, in its own form
			TagLib::StringList values;
			if (k->kind == Key::Names)
				for (const std::string& v : names_in(n.value)) values.append(TagLib::String(v, TagLib::String::UTF8));
			else values.append(TagLib::String(n.value, TagLib::String::UTF8));
			map.replace(key, values);
			for (const char* s : k->stale) map.erase(TagLib::String(s, TagLib::String::UTF8));
			break;
		}
		case Key::Number: {
			const int number = leading_number(n.value);
			if (number <= 0) break;
			if (there != map.end() && !there->second.isEmpty() && leading_number(there->second.front().to8Bit(true)) == number) break;   // "3/12" stays
			map.replace(key, TagLib::StringList(TagLib::String(std::to_string(number), TagLib::String::UTF8)));
			break;
		}
		case Key::Gain: {
			if (!level_kept) break;
			const double v = parse_number(n.value);
			const bool peak = field.find("peak") != std::string::npos;
			if (opus) {
				// Opus has its own: R128 gains against -23 LUFS, no peaks (RFC 7845).
				if (peak) break;
				const char* r128 = field == "track_gain" ? "R128_TRACK_GAIN" : "R128_ALBUM_GAIN";
				map.replace(TagLib::String(r128, TagLib::String::UTF8), TagLib::StringList(TagLib::String(r128_text(v), TagLib::String::UTF8)));
			} else {
				map.replace(key, TagLib::StringList(TagLib::String(peak ? peak_text(v) : gain_text(v), TagLib::String::UTF8)));
			}
			break;
		}
		}
	}
	map.replace(TagLib::String(signature_key(as), TagLib::String::UTF8), TagLib::StringList(TagLib::String(signature(), TagLib::String::UTF8)));
	// ID3v2.3 (what car radios and phones read best), MP4 and WAV keep one value a name: several
	// are given as one, "A; B", as the library writes them.
	if (as == EncodeAs::Mp3 || as == EncodeAs::Aac || as == EncodeAs::Alac || as == EncodeAs::Wav) {
		TagLib::PropertyMap one;
		for (const auto& [key, values] : map) one.replace(key, values.size() > 1 ? TagLib::StringList(TagLib::String(joined(values), TagLib::String::UTF8)) : values);
		map = one;
	}
	return map;
}

// What there is to say of it, if anything.
std::string put_tags(const WorkingFile& file, const ConvertTrack& job, EncodeAs as, bool level_kept, bool same_audio) {
	const TagLib::PropertyMap map = tags_for(job, as, level_kept, same_audio);
	Picture picture;
	bool have_picture = false;
	if (!job.picture.empty()) {
		AlbumRow album;
		album.cover = job.picture;
		album.cover_embedded = job.picture_inside;
		have_picture = load_cover(album, picture);
	} else if (job.ref.subtrack < 0) {
		have_picture = load_embedded_picture(job.ref.path, picture);
	}
	CheckedStream stream(file.file(), file.name());    // TagLib's own would pass over what a full disk did not take
	bool saved;
	{
		TagLib::FileRef ref(&stream, false);
		if (ref.isNull()) throw std::runtime_error("the new file cannot be read for its tags");
		ref.file()->setProperties(map);
		if (have_picture) {
			TagLib::VariantMap p;
			p["data"] = TagLib::ByteVector((const char*)picture.data.data(), (unsigned)picture.data.size());
			p["mimeType"] = TagLib::String(picture.mime, TagLib::String::UTF8);
			p["pictureType"] = TagLib::String("Front Cover");
			p["description"] = TagLib::String();
			ref.file()->setComplexProperties("PICTURE", {p});
		}
		if (auto* mp3 = dynamic_cast<TagLib::MPEG::File*>(ref.file())) saved = mp3->save(TagLib::MPEG::File::ID3v2, TagLib::File::StripOthers, TagLib::ID3v2::v3);
		else if (auto* wav = dynamic_cast<TagLib::RIFF::WAV::File*>(ref.file())) saved = wav->save(TagLib::RIFF::WAV::File::AllTags, TagLib::File::StripOthers, TagLib::ID3v2::v3);
		else saved = ref.save();
	}
	stream.close();
	if (!saved) throw std::runtime_error("the names could not be written into the new file");
	if (!have_picture) return {};
	// A picture some kinds of file have no room for is passed over in the writing, without a word (a block
	// of a FLAC file holds 16 MiB at most).
	CheckedStream written(file.file(), file.name());   // (by its name TagLib opens no file on Windows that is open for writing)
	TagLib::FileRef made(&written, false);
	if (!made.isNull() && !made.file()->complexProperties("PICTURE").isEmpty()) return {};
	return "its picture (" + std::to_string((picture.data.size() + (1u << 20) - 1) >> 20) + " MiB) is too large for this kind of file: left out";
}

}  // namespace

std::string signature_key(EncodeAs as) {
	return as == EncodeAs::Flac || as == EncodeAs::Opus ? "ENCODER" : "ENCODING";
}

std::string signature() {
	return "Arietta " + arietta_release();
}

AudioFormat converted_format(const AudioFormat& music, const ConvertOptions& options) {
	const Target t = target_of(music, options);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = t.rate;
	f.channels = t.channels;
	if (encode_kind(options.as).lossless) {
		f.bits = t.bits;
		f.pcm = t.bits <= 16 ? PcmFormat::S16 : PcmFormat::S32;
	} else {
		f.pcm = PcmFormat::F32;
		f.bits = 24;
	}
	return f;
}

std::string converted_label(const AudioFormat& made, const ConvertOptions& options) {
	const EncodeKind& kind = encode_kind(options.as);
	std::string rate = plain_number(made.rate / 1000.0, 1);
	if (kind.lossless) return std::string(kind.name) + " " + std::to_string(made.bits) + "/" + rate;
	const unsigned kbps = options.kbps > 0 ? options.kbps : kind.usual_kbps;
	return std::string(kind.name) + (kbps > 0 ? " " + std::to_string(kbps) + "k" : std::string(" VBR"));
}

ConvertResult convert_track(const ConvertTrack& job, const ConvertOptions& options, const std::function<bool()>& cancelled) {
	ConvertResult result;
	const std::string work = job.work.empty() ? working_copy_name(job.out) : job.work;
	std::unique_ptr<WorkingFile> file;
	std::unique_ptr<Encoder> encoder;              // (gone before the file it writes into is)
	try {
		if (!can_encode(options.as)) throw std::runtime_error(std::string("this FFmpeg cannot make ") + encode_kind(options.as).name);
		const bool lossless = encode_kind(options.as).lossless;
		const std::unique_ptr<Source> source = open_source(job.ref);
		const AudioFormat first = source->format();
		const Target target = target_of(first, options);
		const bool emphasised = source->emphasised();
		std::unique_ptr<Processor> stages = stages_for(first, target, emphasised, lossless);
		const AudioFormat in = stages ? stages->output_format() : first;
		// The level stays where nothing was mixed (the loudness measured holds), and the samples
		// stay the samples where no stage is at work.
		const bool level_kept = target.channels == first.channels;
		const bool same_audio = !stages;
		std::string why;
		file = WorkingFile::make(work, &why);
		if (!file) throw std::runtime_error(why);
		encoder = std::make_unique<Encoder>(file->file(), in, EncodeOptions{options.as, options.kbps});
		std::vector<uint8_t> raw(256 * 1024), out;
		uint64_t frames = 0;
		const auto put = [&](const uint8_t* data, size_t bytes) {
			encoder->write(data, bytes);
			frames += bytes / in.frame_bytes();
		};
		const auto note = [&] {
			if (!stages) return;
			const std::string said = stages->report();
			if (!said.empty()) result.notes.push_back(said);
		};
		// The track before goes through the stages ahead of this one, and what comes out for it is let go.
		const Grid grid(first, in.rate);
		const bool filtered = stages && (first.kind == SampleKind::DSD || target.rate != first.rate || emphasised);
		uint64_t before = 0, pass = 0, most = UINT64_MAX;
		const auto put_out = [&] {
			const size_t frame = in.frame_bytes(), have = out.size() / frame;
			const size_t skip = (size_t)std::min<uint64_t>(pass, have), take = (size_t)std::min<uint64_t>(have - skip, most - std::min(most, frames));
			pass -= skip;
			put(out.data() + skip * frame, take * frame);
			out.clear();
		};
		if (filtered && !job.before.empty()) {
			const RunUp run = run_up(job.before, first, emphasised, grid);
			before = run.before;
			const uint64_t ahead = run.audio.size() / first.frame_bytes();
			pass = grid.out(before) - grid.out(before - ahead);
			if (ahead > 0) stages->process(run.audio.data(), run.audio.size(), out);
			put_out();
		}
		uint64_t taken = 0;
		bool changed = false;
		AudioFormat now = first;
		for (uint64_t round = 0;; ++round) {
			const size_t frame = now.frame_bytes() == 0 ? 1 : now.frame_bytes();
			const size_t chunk = raw.size() - raw.size() % frame;
			for (;; ++round) {
				if (cancelled && round % 16 == 0 && cancelled()) throw std::runtime_error("stopped");
				const size_t n = source->read(raw.data(), chunk);
				// (Silence for what a disk did not give is no copy, and would be kept as one.)
				if (const std::string why = source->not_read(); !why.empty()) throw std::runtime_error(why);
				if (n == 0) break;
				taken += n / frame;
				if (stages) {
					stages->process(raw.data(), n, out);
					put_out();
				} else {
					put(raw.data(), n);
				}
			}
			if (stages) {
				// The beginning of the track behind it, as far as the last samples of this one look ahead.
				if (filtered && !changed && !source->again()) {
					if (const std::vector<uint8_t> next = beginning_of(job.after, now, emphasised); !next.empty()) {
						most = grid.out(before + taken) - grid.out(before);
						stages->process(next.data(), next.size(), out);
						put_out();
					}
				}
				stages->finish(out);
				put_out();
				note();
			}
			// Audio of another kind further on (a recording that changes its rate): brought to the same.
			double from = 0;
			if (!source->again() || !source->go_on(from)) break;
			now = source->format();
			changed = true;
			stages = stages_for(now, target, emphasised, lossless);
			const AudioFormat next = stages ? stages->output_format() : now;
			if (!next.same_stream_format(in) || next.bits != in.bits) throw std::runtime_error("the audio changes its kind part way through in a way the converter cannot join");
		}
		if (const uint64_t damaged = source->damaged_frames(); damaged > 0)
			result.notes.push_back(std::to_string(damaged) + (damaged == 1 ? " piece of its audio is" : " pieces of its audio are") + " damaged or missing: left out of the new file, or silence in it");
		encoder->finish();
		encoder.reset();
		if (std::string said = put_tags(*file, job, options.as, level_kept, same_audio); !said.empty()) result.notes.push_back(std::move(said));
		result.sum = sum_of(file->file());
		if (result.sum.empty()) throw std::runtime_error("the new file cannot be read back");
		if (!file->flush()) throw std::runtime_error("the new file could not be written to the disk (" + std::string(std::strerror(errno)) + ")");
		if (!file->in_place()) throw std::runtime_error("the new file is no longer where it was made (is another program at work there?)");
		if (!file->leave()) throw std::runtime_error("the new file could not be closed (" + std::string(std::strerror(errno)) + ")");
		std::error_code e;
		if (job.work.empty()) fs::rename(work, job.out, e);
		if (e) {
			ConvertFolder::let_go(work, result.sum);
			throw std::runtime_error("the new file could not be put in its place (" + e.message() + ")");
		}
		result.seconds = (double)frames / in.rate;
		result.made = converted_label(in, options);
		result.ok = true;
	} catch (const std::exception& e) {
		result.problem = e.what();
	}
	encoder.reset();
	return result;                                 // (a file that is not whole goes with the end of this)
}

std::string safe_file_name(const std::string& name, size_t bytes) {
	std::string out;
	for (const char c : name) {
		const auto u = (unsigned char)c;
		if (u < 0x20 || u == 0x7f) out += ' ';
		else if (std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos) out += c == '"' ? '\'' : c == ':' ? '-' : '_';
		else out += c;
	}
	// Spaces run together, and none at either end; no dot at the beginning (a hidden file, which
	// phones and players pass over: "...And You Will Know Us" is "And You Will Know Us").
	std::string tidy;
	for (const char c : out)
		if (!((c == ' ' || c == '.') && tidy.empty()) && !(c == ' ' && tidy.back() == ' ')) tidy += c;
	if (tidy.size() > bytes) {
		size_t cut = bytes;
		while (cut > 0 && ((unsigned char)tidy[cut] & 0xC0) == 0x80) --cut;      // not inside a letter
		tidy.resize(cut);
	}
	while (!tidy.empty() && (tidy.back() == ' ' || tidy.back() == '.')) tidy.pop_back();
	if (tidy.empty()) return "_";
	// Names Windows keeps for devices, with or without an ending.
	std::string stem = upper(tidy.substr(0, tidy.find('.')));
	while (!stem.empty() && stem.back() == ' ') stem.pop_back();
	static const std::set<std::string> kept = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
	                                           "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
	if (kept.count(stem)) tidy = "_" + tidy;
	return tidy;
}

namespace {

int64_t time_of(const std::string& path) {
	std::error_code e;
	const auto time = fs::last_write_time(path, e);
	return e ? 0 : (int64_t)time.time_since_epoch().count();
}

std::string hash_of(const std::vector<std::string>& texts) {
	uint64_t hash = 14695981039346656037ull;          // FNV-1a
	for (const std::string& text : texts) {
		for (const unsigned char c : text) hash = (hash ^ c) * 1099511628211ull;
		hash = (hash ^ 0xff) * 1099511628211ull;
	}
	char out[24];
	std::snprintf(out, sizeof out, "%016llx", (unsigned long long)hash);
	return out;
}

// What a file is made from and how is the question the helper is asked (with the file's place
// inside the folder, so that the same card under another mount point is the same), and the music
// file and picture as they are now: this.
std::vector<std::string> stamps_of(const std::string& music, const std::string& picture) {
	std::error_code e;
	std::vector<std::string> out = {std::to_string(fs::file_size(music, e)), std::to_string(time_of(music))};
	if (!picture.empty()) out.push_back(std::to_string(time_of(picture)));
	return out;
}

std::string key_of(const std::string& question, const std::vector<std::string>& stamps) {
	std::vector<std::string> texts = {question};
	texts.insert(texts.end(), stamps.begin(), stamps.end());
	return hash_of(texts);
}

Origin origin_of(const TrackRef& t, const std::string& signature) {
	const std::string part = std::to_string(t.subtrack) + "/" + (t.area == TrackRef::Area::Multichannel ? "1" : "0") + "/" + plain_number(t.from);
	Origin o;
	o.place = hash_of({t.path, part});
	if (!signature.empty()) o.music = hash_of({signature, part});
	return o;
}
Origin origin_of(const TrackRow& t, const std::string& signature) {
	Origin o = origin_of(t.ref(), signature);
	o.track = std::to_string(t.id) + "@" + std::to_string(t.added);
	return o;
}

// The same by the signature an Arietta before 1.0.0 kept of the file, which the records it wrote have: where the library
// has read the file again since, it holds one of another kind. Made only where the record knows no other.
class OlderSignatures {
public:
	// Empty where the library's own is an older one still.
	const std::string& of(const std::string& path, const std::string& signature) {
		static const std::string none;
		if (signature_kind(signature) != kSignatureKind || signature.empty()) return none;
		const auto [it, unknown] = made_.try_emplace(path);
		if (unknown) it->second = file_signature(path, 4);
		return it->second;
	}
	template <class Track>
	bool same_recording(const Track& t, const std::string& path, const std::string& signature, const Origin& o) {
		if (origin_of(t, signature).same_recording(o)) return true;
		if (o.music.empty()) return false;
		const std::string& older = of(path, signature);
		return !older.empty() && origin_of(t, older).same_recording(o);
	}

private:
	std::unordered_map<std::string, std::string> made_;
};

// Where the music is now that files here were made from.
class Originals {
public:
	explicit Originals(Library& library) : library_(library) {}
	// Whether the recording is on the disk, in another file than this one that was made from it: then this one can go.
	bool there(const Origin& o, const std::string& file) {
		TrackRow t;
		if (row_of(o, t))
			if (const std::string signature = library_.signature_of(t.id); older_.same_recording(t, t.path, signature, o) && is_other_file(t.path, file) && is_still(t.path, signature)) return true;
		const auto [path, signature, now, ref] = at_its_place(o);
		return now.known() && older_.same_recording(ref, path, signature, o) && is_other_file(path, file) && is_still(path, signature);
	}
	bool same_recording(const TrackRow& t, const std::string& signature, const Origin& o) { return older_.same_recording(t, t.path, signature, o); }
	const std::string& older_signature(const std::string& path, const std::string& signature) { return older_.of(path, signature); }
	// Whether a file holds the music it had when the library read it (there need not have been a scan since).
	bool is_still(const std::string& path, const std::string& signature) {
		const auto [it, fresh] = still_.try_emplace(path);
		if (!fresh) return it->second;
		// (Not one that was cut short since: a FLAC file's own checksum stands at its beginning.)
		std::error_code e;
		const int64_t known = library_.size_of(path);
		if (known > 0 && (int64_t)fs::file_size(path, e) < known) return it->second = false;
		// Read before there were signatures: its place is all there is to go by.
		it->second = signature.empty() || file_signature(path, signature_kind(signature)) == signature;
		return it->second;
	}
	// Whether the library has the track still, be it on a disk that is not connected now.
	bool kept(const Origin& o) {
		TrackRow t;
		std::error_code e;
		return (row_of(o, t) && (t.present || fs::exists(t.path, e))) || at_its_place(o).origin.known();
	}
	// Whether the library has the very recording at another place than `than`'s.
	bool elsewhere(const Origin& o, const Origin& than) {
		look();
		if (o.music.empty()) return false;
		const auto [from, to] = places_of_.equal_range(o.music);
		if (std::any_of(from, to, [&](const auto& p) { return p.second != than.place; })) return true;
		if (from != to) return false;
		// (Of a record from before: the track it was made from, wherever that is now.)
		TrackRow t;
		if (!row_of(o, t)) return false;
		const std::string signature = library_.signature_of(t.id);
		return origin_of(t, signature).place != than.place && older_.same_recording(t, t.path, signature, o);
	}
	// A file that is to be removed or written anew is nobody's original any more.
	void leaves(const std::string& file) { leaving_.insert(file); }

private:
	bool row_of(const Origin& o, TrackRow& t) {
		int64_t id = 0;
		if (std::from_chars(o.track.data(), o.track.data() + o.track.size(), id).ec != std::errc()) return false;
		return library_.track(id, t) && o.track == std::to_string(t.id) + "@" + std::to_string(t.added);
	}
	bool is_other_file(const std::string& path, const std::string& file) const {
		std::error_code e;
		if (leaving_.count(path) || !fs::exists(path, e)) return false;
		const bool one = fs::equivalent(path, file, e);
		return !e && !one;
	}
	// What the library has at the place the music had, under whatever number (a library made anew gives others).
	struct Place {
		std::string path, signature;
		Origin origin;
		TrackRef ref;
	};
	void look() {
		if (looked_) return;
		looked_ = true;
		library_.each_track([&](const TrackRef& ref, const std::string& signature) {
			Origin now = origin_of(ref, signature);
			const std::string place = now.place;
			if (!now.music.empty()) places_of_.emplace(now.music, place);
			places_.try_emplace(place, Place{ref.path, signature, std::move(now), ref});
		});
	}
	Place at_its_place(const Origin& o) {
		if (o.place.empty()) return {};
		look();
		const auto found = places_.find(o.place);
		return found == places_.end() ? Place() : found->second;
	}
	Library& library_;
	std::set<std::string> leaving_;
	bool looked_ = false;
	std::unordered_map<std::string, Place> places_;
	std::unordered_multimap<std::string, std::string> places_of_;      // by the recording
	std::unordered_map<std::string, bool> still_;
	OlderSignatures older_;
};

// Whether a file is the library's own: it knows it, or will at the next scan, since it lies in one of its folders.
bool in_library(Library& library, const std::string& file) {
	std::error_code e;
	const fs::path real = fs::weakly_canonical(file, e);
	if (library.holds_file(file) || (!real.empty() && library.holds_file(real.generic_string()))) return true;
	for (const Library::Root& root : library.roots())
		if (const fs::path inside = real.lexically_relative(fs::weakly_canonical(root.path, e)); !inside.empty() && *inside.begin() != "..") return true;
	return false;
}

enum class State { Fresh, Outdated, Current, Foreign, Library, Outside };

struct Item {
	const TrackRow* row = nullptr;
	std::string rel, out;
	std::set<std::string> owners;
	std::set<std::string> was_for;     // what the file it takes the place of was there for
	ConvertTrack track;
	std::string key;
	std::vector<std::string> stamps;   // of its music and picture, as they were for the key
	Origin origin;
	State state = State::Fresh;
	bool unsure = false;               // left alone since nobody knows what it was made from
	bool itself = false;               // the very file the music is in
	std::string was;                   // what may be there and give way to the new file (ConvertFolder::Step)
};

// The names of files in a folder that may not tell capitals apart (FAT, exFAT, NTFS, macOS' disks), so
// that two spellings can be one file: by what is left of a name without capitals, accents and signs, the
// names to ask the disk about.
struct Alike {
	std::unordered_multimap<std::string, std::string> names;
	void add(const std::string& rel) { names.emplace(fold(rel), rel); }
	// The one of them that is the same file as `rel`, in another spelling; empty: none.
	std::string same_file(const std::string& folder, const std::string& rel) const {
		std::error_code e;
		const auto [from, to] = names.equal_range(fold(rel));
		for (auto it = from; it != to; ++it)
			if (it->second != rel && fs::equivalent(fs::path(folder) / it->second, fs::path(folder) / rel, e)) return it->second;
		return {};
	}
};

// The first name, without its number, is what this one is, but for capitals.
bool is_name_of(const std::string& first, const std::string& rel) { return upper(rel) == upper(first) || upper(without_number(rel).first) == upper(first); }

bool makes(State state, bool replace) {
	return state == State::Fresh || state == State::Outdated || (replace && state != State::Library && state != State::Outside);
}

struct Planned {
	std::map<int64_t, TrackRow> rows;
	std::vector<Item> items;
	std::vector<size_t> order;                   // the job's tracks as items (a track twice is one file)
	std::set<std::string> owners;                // what the job is for
	std::set<std::string> leaves;                // the record's files that go in step
	ConvertPlan plan;
	std::unordered_multimap<std::string, int64_t> known_by;     // the job's tracks by each part of their origins
	std::map<int64_t, size_t> item_of;
	// The tracks of this job that are the music of a file.
	std::set<int64_t> tracks_of(const Origin& o) const {
		std::set<int64_t> ids;
		for (const std::string& part : {"t" + o.track, "p" + o.place, "m" + o.music})
			if (const auto [from, to] = known_by.equal_range(part); part.size() > 1)
				for (auto it = from; it != to; ++it) ids.insert(it->second);
		return ids;
	}
};

// Whether a file made here for this job alone, and no longer part of it, goes in step: it is there and as long as it
// was made (its bytes are looked at when it goes), is not one the job wants under another spelling, and cannot be the only recording left (the library's
// own by now, and what it was made from is gone, or nobody knows what that was).
bool goes(Library& library, Originals& originals, const std::string& folder, const Alike& wanted, const std::string& rel, const Made& made) {
	const std::string file = (fs::path(folder) / rel).generic_string();
	std::error_code e;
	return made.proven() && stays_inside(folder, rel) && is_a_file(file) && fs::file_size(file, e) == made.size && wanted.same_file(folder, rel).empty() && (!in_library(library, file) || originals.there(made.origin, file));
}

Planned plan_job(Library& library, const ConvertJob& job, Record& record) {
	Planned p;
	const EncodeKind& kind = encode_kind(job.options.as);
	for (TrackRow& t : library.tracks(job.tracks)) p.rows.emplace(t.id, std::move(t));
	const bool owned = job.owners.size() == job.tracks.size();
	if (owned)
		for (const std::string& o : job.owners)
			if (!o.empty()) p.owners.insert(o);

	// Albums of several discs get the disc in front of the number.
	std::map<int64_t, int> most_disc;
	for (const auto& [id, t] : p.rows) most_disc[t.album_id] = std::max(most_disc[t.album_id], t.disc);
	std::map<int64_t, AlbumRow> albums;
	std::map<std::string, std::string> pictures;
	std::set<std::string> taken;               // names given, in capitals (some file systems do not tell them apart)
	Alike recorded;
	std::unordered_map<std::string, std::set<int>> numbered;   // the numbers the record has behind a name
	for (const auto& [rel, made] : record) {
		recorded.add(rel);
		const auto [name, n] = without_number(rel);
		numbered[fold(name)].insert(n);
	}

	// What each track is to be called in the folder ("Artist/Album/01 Title"), and which music it is.
	struct Known {
		std::string name, signature;
		Origin origin;
	};
	std::map<int64_t, Known> known;
	auto& known_by = p.known_by;
	bool one_is_away = false;                  // the music of one of the tracks is not there
	for (const auto& [id, t] : p.rows) {
		std::error_code gone;
		one_is_away = one_is_away || !fs::exists(t.path, gone);
		const std::string artist = !t.album_artist.empty() ? t.album_artist : !t.artist.empty() ? t.artist : "Unknown artist";
		const std::string album = !t.album.empty() ? t.album : "Unknown album";
		std::string title = t.title;
		if (title.empty()) title = fs::path(t.path).stem().generic_string();
		std::string number;
		if (t.track > 0) {
			char text[16];
			std::snprintf(text, sizeof text, "%02d ", t.track);
			number = text;
			if (most_disc[t.album_id] > 1 && t.disc > 0) number = std::to_string(t.disc) + "-" + number;
		}
		Known& k = known[id];
		k.name = safe_file_name(artist) + "/" + safe_file_name(album) + "/" + safe_file_name(number + title, 120);
		k.signature = library.signature_of(id);
		k.origin = origin_of(t, k.signature);
		for (const std::string& part : {"t" + k.origin.track, "p" + k.origin.place, "m" + k.origin.music})
			if (part.size() > 1) known_by.emplace(part, id);
	}
	const auto tracks_of = [&](const Origin& o) { return p.tracks_of(o); };
	Originals originals(library);
	std::vector<std::pair<Origin, std::set<std::string>>> handed_on;     // files whose name another track gets, and what they were for
	auto& item_of = p.item_of;
	std::map<std::string, bool> inside;        // by the folder in the folder
	for (size_t j = 0; j < job.tracks.size(); ++j) {
		const auto found = p.rows.find(job.tracks[j]);
		if (found == p.rows.end()) continue;
		const TrackRow& t = found->second;
		const std::string owner = owned ? job.owners[j] : std::string();
		if (const auto again = item_of.find(t.id); again != item_of.end()) {
			if (!owner.empty()) p.items[again->second].owners.insert(owner);
			p.order.push_back(again->second);
			continue;
		}
		const auto& [stem, signature, origin] = known.at(t.id);
		Item item;
		item.row = &t;
		if (!owner.empty()) item.owners.insert(owner);
		ConvertTrack& c = item.track;
		c.ref = t.ref();
		// The listener's corrections over what the file says; the rest of the library's reading
		// only where the file says nothing (its names may be put otherwise: "A, B" for two artists).
		for (const auto& [field, value] : library.corrections(t.id))
			if (field != "picture") c.names.push_back({field, value});
		for (const auto& [field, value] : std::vector<std::pair<const char*, std::string>>{{"?title", t.title},
		                                                                                    {"?artist", t.artist},
		                                                                                    {"?album", t.album},
		                                                                                    {"?albumartist", t.album_artist},
		                                                                                    {"?date", t.date},
		                                                                                    {"?track", t.track > 0 ? std::to_string(t.track) : ""},
		                                                                                    {"?disc", t.disc > 0 ? std::to_string(t.disc) : ""}})
			if (!value.empty()) c.names.push_back({field, value});
		// A part of a file or of a disc has no tags of its own to take these from. (A whole file has:
		// named for it as well, every file made before would count as out of date.)
		if (t.subtrack >= 0 || t.from > 0 || t.to > 0) {
			const auto [composers, genres] = library.composers_and_genres(t.id);
			if (!composers.empty()) c.names.push_back({"?composer", composers});
			if (!genres.empty()) c.names.push_back({"?genre", genres});
		}
		if (t.measured) {
			// What Arietta measured, which holds for the file made (DSD is measured as the PCM it is
			// made into at 0 dB, which is what the converter makes of it); left out by the helper
			// where a mix changes the level.
			if (t.loudness.has_track) {
				c.names.push_back({"track_gain", plain_number(t.loudness.track_gain_db)});
				c.names.push_back({"track_peak", plain_number(t.loudness.track_peak)});
			}
			if (t.loudness.has_album) {
				c.names.push_back({"album_gain", plain_number(t.loudness.album_gain_db)});
				c.names.push_back({"album_peak", plain_number(t.loudness.album_peak)});
			}
		}
		auto album_row = albums.find(t.album_id);
		if (album_row == albums.end()) {
			AlbumRow row;
			if (t.album_id == 0 || !library.album(t.album_id, row)) row = AlbumRow{};
			album_row = albums.emplace(t.album_id, std::move(row)).first;
		}
		c.picture = album_row->second.cover;
		c.picture_inside = album_row->second.cover_embedded;
		// Old cards used the absolute source paths. Recognise those keys in place
		// and upgrade on the next successful sync. Keep the actual helper request
		// unchanged. Without a signature there is no safe path-independent key.
		const std::vector<std::string> stamps = stamps_of(t.path, c.picture);
		if (!signature.empty() && !c.picture.empty()) {
			auto [it, fresh] = pictures.try_emplace(c.picture);
			if (fresh) it->second = c.picture == t.path ? signature : file_signature(c.picture, 1);   // (the kind the records of folders made before hold)
		}
		std::string keyed, key, legacy, older_key;
		const auto keys_at = [&](const std::string& rel) {
			if (rel == keyed) return;
			keyed = rel;
			ConvertTrack placed = c;
			placed.out = rel;
			key = legacy = key_of(convert_question(placed, job.options), stamps);
			if (signature.empty()) return;
			placed.ref.path = signature;
			if (const auto picture = pictures.find(c.picture); picture != pictures.end() && !picture->second.empty()) placed.picture = picture->second;
			key = "s1:" + key_of(convert_question(placed, job.options), stamps);
			older_key.clear();
		};
		// The same key as an Arietta before 1.0.0 made it of this very music and these names.
		const auto is_older_key = [&](const Made& made) {
			if (made.key.empty() || made.origin.track != origin.track || made.origin.music == origin.music) return false;
			if (older_key.empty()) {
				const std::string& older = originals.older_signature(t.path, signature);
				if (older.empty()) return false;
				ConvertTrack placed = c;
				placed.out = keyed;
				placed.ref.path = older;
				if (c.picture == t.path) placed.picture = older;
				else if (const auto picture = pictures.find(c.picture); picture != pictures.end() && !picture->second.empty()) placed.picture = picture->second;
				older_key = "s1:" + key_of(convert_question(placed, job.options), stamps);
			}
			return made.key == older_key;
		};
		item.origin = origin;
		item.stamps = stamps;

		// Its name in the folder: the one its file has there, else the first that is free, with " (2)" and so
		// on behind it where a file made from other music has the name (another edition of the album).
		// A file that was not made here leaves the name without a number to it as well, and is left as it is.
		const auto name_at = [&](int n) { return stem + (n > 1 ? " (" + std::to_string(n) + ")" : "") + kind.ending; };
		struct Name {
			std::string rel, out;
			std::string entry;                     // the record's name for the file that is there: this one, or another spelling of it
			bool there = false, itself = false;    // the file is there; and is the very one the music is in
			bool left = false;                     // it is not to be touched
		};
		enum class Use { Own, Free, Taken };
		std::error_code e;
		const auto use_of = [&](Name& name, const Made& made) {
			const Origin& from = made.origin;
			keys_at(name.rel);
			if (made.key == key || made.key == legacy || is_older_key(made)) return Use::Own;
			const bool own = in_library(library, name.out), same = originals.same_recording(t, signature, from);
			if (own && !(same && originals.is_still(t.path, signature)) && !originals.there(from, name.out)) {
				// It may be the only recording of its music there is.
				name.left = !from.known();
				return from.known() ? Use::Taken : Use::Free;
			}
			if (same) {
				// (Two files of the same music in one job, a copy beside its original: each keeps its own.)
				const auto other = from.place.empty() || from.place == origin.place ? known_by.end() : known_by.find("p" + from.place);
				return other != known_by.end() && is_name_of(known.at(other->second).name + kind.ending, name.rel) ? Use::Taken : Use::Own;
			}
			// (What a file of a record from before was made from nobody knows: it can be all there is of a track
			// that cannot be made now.)
			if (!from.known()) return one_is_away && name.there ? Use::Taken : Use::Free;
			// The track or its place, with other music now: a better file of it. But not where the library has the very
			// recording elsewhere: then it is that one's.
			if (from.same(origin) && !originals.elsewhere(from, origin)) return Use::Own;
			// Another's, for as long as that is in the library; a track of this very job may leave the name (numbers
			// put right). But never a file the listener has changed, or a track of the library in its own right.
			if (own || fs::file_size(name.out, e) != made.size) return Use::Taken;
			if (const std::set<int64_t> ids = tracks_of(from); !ids.empty())
				return std::any_of(ids.begin(), ids.end(), [&](int64_t id) { return is_name_of(known.at(id).name + kind.ending, name.rel); }) ? Use::Taken : Use::Free;
			return originals.kept(from) ? Use::Taken : Use::Free;
		};
		const auto look_at = [&](Name& name, bool numbered_name) {
			if (taken.count(upper(name.rel))) return Use::Taken;
			name.out = (fs::path(job.folder) / name.rel).generic_string();
			name.there = fs::exists(name.out, e);
			name.itself = name.there && fs::equivalent(name.out, t.path, e);
			if (name.there) name.entry = record.count(name.rel) ? name.rel : recorded.same_file(job.folder, name.rel);
			if (name.itself) return Use::Own;
			const auto made = record.find(name.entry);
			if (made != record.end()) return use_of(name, made->second);
			return name.there && numbered_name ? Use::Taken : Use::Free;
		};
		Name its;
		std::set<int> numbers = numbered[fold(name_at(1))];
		if (const std::string own = fs::path(t.path).lexically_relative(job.folder).generic_string(); is_name_of(name_at(1), own)) numbers.insert(without_number(own).second);
		for (int n = 1;;) {
			Name name;
			name.rel = name_at(n);
			const Use use = look_at(name, n > 1);
			if (use == Use::Own || (use == Use::Free && its.rel.empty())) its = name;
			if (use == Use::Own) break;
			if (its.rel.empty()) {
				++n;
				continue;
			}
			const auto next = numbers.upper_bound(n);           // its own may have a higher one
			if (next == numbers.end()) break;
			n = *next;
		}
		item.rel = its.rel;
		item.out = its.out;
		taken.insert(upper(item.rel));
		if (!its.entry.empty() && its.entry != item.rel) {
			// Capitals put right since, in a folder that does not tell them apart: the record's as well.
			auto moved = record.extract(its.entry);
			moved.key() = item.rel;
			record.insert(std::move(moved));
		}
		c.out = item.out;
		keys_at(item.rel);
		item.key = key;
		const auto made = record.find(item.rel);
		// A file of the library's own music is never written over, whatever is asked: the place
		// chosen may be the music folder, laid out as the converter lays its files out, and then
		// the file a track is made into is the very file it is made from, or another copy of it.
		// The very file: also where the converter made it once, from music that is gone since.
		item.itself = its.itself;
		const auto [here, unknown] = inside.try_emplace(fs::path(item.rel).parent_path().generic_string());
		if (unknown) here->second = stays_inside(job.folder, item.rel);
		if (!here->second && !its.itself) item.state = State::Outside;
		else if (!its.there) item.state = State::Fresh;
		else if (its.itself || its.left) item.state = State::Library, item.unsure = !its.itself;
		else if (made == record.end() || fs::file_size(item.out, e) != made->second.size) item.state = in_library(library, item.out) ? State::Library : State::Foreign;  // not made here, or changed since
		else item.state = (made->second.key == item.key || made->second.key == legacy || is_older_key(made->second)) ? State::Current : State::Outdated;
		switch (item.state) {
		case State::Fresh: ++p.plan.fresh; break;
		case State::Outdated: ++p.plan.outdated; break;
		case State::Current: ++p.plan.current; break;
		case State::Foreign:
		case State::Outside: ++p.plan.foreign; break;
		case State::Library: ++p.plan.library; break;
		}
		if (made != record.end()) {
			// What a file was there for stays with its name, or goes with its music where that has another now.
			const Origin& from = made->second.origin;
			if (!from.known() || from.same(origin) || (its.there && tracks_of(from).empty())) item.was_for = made->second.owners;
			else handed_on.emplace_back(from, made->second.owners);
		}
		item_of.emplace(t.id, p.items.size());
		p.order.push_back(p.items.size());
		p.items.push_back(std::move(item));
	}
	for (const auto& [from, owners] : handed_on)
		for (const int64_t id : tracks_of(from)) p.items[item_of.at(id)].owners.insert(owners.begin(), owners.end());
	p.plan.tracks = p.items.size();
	if (job.in_step) {
		std::set<std::string> wanted;
		Alike alike;
		for (const Item& item : p.items) {
			wanted.insert(item.rel), alike.add(item.rel);
			if (makes(item.state, job.replace)) originals.leaves(item.out);       // something else by then
		}
		for (const auto& [rel, made] : record) {
			if (wanted.count(rel)) continue;
			bool theirs = false, others = false;
			for (const std::string& o : made.owners) (p.owners.count(o) ? theirs : others) = true;
			// (Not while a track whose music it is has no file of its own to come: see convert_tracks.)
			const std::set<int64_t> of = p.tracks_of(made.origin);
			const bool needed = std::any_of(of.begin(), of.end(), [&](int64_t id) {
				const Item& item = p.items[p.item_of.at(id)];
				return !item.itself && !makes(item.state, job.replace) && !(item.state == State::Current && record.at(item.rel).proven());
			});
			if (theirs && !others && !needed && goes(library, originals, job.folder, alike, rel, made)) {
				originals.leaves((fs::path(job.folder) / rel).generic_string());
				p.leaves.insert(rel);
			}
		}
		p.plan.removed = p.leaves.size();
	}
	return p;
}

// The tracks an album's track is between on its disc: those that run on into it, by their numbers, and
// the one behind it. The library's, whether this job has them or not, so that a track written by
// itself fits between the others as it would in one go with them.
class Neighbours {
public:
	explicit Neighbours(Library& library) : library_(library) {}
	void put(const TrackRow& t, ConvertTrack& c) {
		if (t.album_id == 0 || t.track <= 0) return;
		if (t.album_id != album_ || t.alternate != alternate_) {
			album_ = t.album_id;
			alternate_ = t.alternate;
			tracks_.clear();
			for (TrackRow& row : library_.album_tracks(t.album_id, t.alternate)) tracks_[{row.area, row.disc, row.track}].push_back(std::move(row));
		}
		for (int number = t.track - 1; const TrackRow* one = at(t, number); --number) {
			// Parts of one file that follow each other (a sheet's tracks, the chapters of a long book) are one.
			if (!c.before.empty() && one->path == c.before.back().path && one->to > one->from && one->to == c.before.back().from) c.before.back().from = one->from;
			else c.before.push_back(one->ref());
		}
		std::reverse(c.before.begin(), c.before.end());
		if (const TrackRow* one = at(t, t.track + 1)) c.after = one->ref();
	}

private:
	// The one track of that number that is of the same kind; none where there are several.
	const TrackRow* at(const TrackRow& t, int number) const {
		const TrackRow* found = nullptr;
		if (const auto all = tracks_.find({t.area, t.disc, number}); all != tracks_.end())
			for (const TrackRow& row : all->second)
				if (row.format == t.format && row.rate == t.rate && row.channels == t.channels && row.alternate == t.alternate) {
					if (found) return nullptr;
					found = &row;
				}
		return found;
	}
	Library& library_;
	int64_t album_ = 0;
	bool alternate_ = false;
	std::map<std::tuple<int, int, int>, std::vector<TrackRow>> tracks_;
};

}  // namespace

namespace {
std::string whole_name(const std::string& folder) {
	std::error_code e;
	const fs::path whole = fs::absolute(folder, e);
	return e ? folder : whole.generic_string();
}
}  // namespace

ConvertPlan convert_plan(Library& library, const ConvertJob& asked) {
	ConvertJob job = asked;
	job.folder = whole_name(job.folder);
	ConvertFolder folder(job.folder);
	ConvertPlan refused;
	return folder.look(refused.refused) ? plan_job(library, job, folder.record).plan : refused;
}

ConvertReport convert_tracks(Library& library, const ConvertJob& asked, const std::function<void(const ConvertProgress&)>& progress) {
	ConvertReport report;
	ConvertJob job = asked;
	job.folder = whole_name(job.folder);
	std::error_code e;
	const bool new_folder = fs::create_directories(job.folder, e);
	ConvertFolder folder(job.folder);
	if (std::string refused; !folder.open(refused)) {
		report.problems.emplace_back(job.folder, refused);
		return report;
	}
	Record& record = folder.record;
	Planned p = plan_job(library, job, record);
	std::vector<Item>& items = p.items;
	for (const Item& item : items) folder.spoken_for.insert(fold(item.rel));

	ConvertProgress said;
	said.total = items.size();
	std::vector<size_t> todo;
	std::vector<std::string> questions, works;
	std::vector<double> seconds;
	std::vector<ConvertTrack> tracks;
	Neighbours neighbours(library);
	for (size_t i = 0; i < items.size(); ++i) {
		Item& item = items[i];
		const auto cannot = [&](const std::string& why) {
			report.problems.emplace_back(item.row->ref().label(), why);
			++said.done;
		};
		if (item.state == State::Outside) {
			cannot("its folder there is a link that leads out of the folder chosen: left as it is");
			continue;
		}
		if (!makes(item.state, job.replace)) {
			++report.kept;
			if (item.state == State::Library) ++report.library;
			++said.done;
			continue;
		}
		if (!fs::exists(item.row->path, e)) {
			// (Not left to the helper: in a folder of the library this very job may write another track there first.)
			cannot("its file is not there");
			continue;
		}
		fs::create_directories(fs::path(item.out).parent_path(), e);
		if (e) {
			cannot("the folder " + fs::path(item.out).parent_path().generic_string() + " could not be made (" + e.message() + ")");
			continue;
		}
		// What may give way: asked to make all again, whatever is there now, but for the library's own music, which it
		// may be though it is as long as what was made there; else what the record knows.
		if (item.state != State::Fresh && job.replace && !in_library(library, item.out)) item.was = "=" + ConvertFolder::seen(item.out).erase(0, 1);
		else if (item.state != State::Fresh) item.was = record.at(item.rel).proven() ? record.at(item.rel).sum : kKept;
		item.track.work = working_copy_name(item.out);
		works.push_back(item.track.work);
		todo.push_back(i);
		neighbours.put(*item.row, item.track);
		questions.push_back(convert_question_now(item.track, job.options));
		// Decoding and encoding a whole track: four times its length is slow, not hung.
		seconds.push_back(std::max(120.0, item.row->seconds * 4 + 60));
		tracks.push_back(item.track);
	}
	bool complete = true;
	if (std::string why; !folder.names_work(works, why)) {
		report.problems.emplace_back(job.folder, why);
		questions.clear();
		complete = false;
	}
	if (progress) progress(said);

	// (By what was read, which a file changed since the last scan is not known by yet.)
	const auto as_read = [&](const Item& item) {
		const std::string known = library.signature_of(item.row->id);
		return known.empty() ? item.origin : origin_of(*item.row, file_signature(item.row->path, signature_kind(known)));
	};
	std::vector<bool> made(items.size(), false);
	std::vector<ConvertResult> results(questions.size());
	// A name may pass from one track of the job to another (numbers put right, tracks put in between), and the
	// file that is there now is then the only one there is of that other: it goes when that one has its own, or
	// both change their places in one step.
	std::map<size_t, std::set<size_t>> waiting;    // finished files, and the tracks whose only one is in their place
	// (In a folder of the library that can also be the music another one is still to be made from.)
	std::multimap<std::string, size_t> to_be_read;
	for (const size_t i : todo)
		if (items[i].row->path.starts_with(job.folder)) to_be_read.emplace(items[i].row->path, i);
	const auto displaced = [&](const Item& item) {
		std::set<size_t> others;
		for (auto [it, end] = to_be_read.equal_range(item.out); it != end; ++it)
			if (&items[it->second] != &item) others.insert(it->second);
		const auto was = record.find(item.rel);
		if (item.was == kKept || was == record.end() || !was->second.origin.known() || !fs::exists(item.out, e)) return others;
		const std::set<int64_t> of = p.tracks_of(was->second.origin);
		if (of.count(item.row->id)) return others;
		for (const int64_t id : of) others.insert(p.item_of.at(id));
		return others;
	};
	// Whether a track has a file of its own here; and whether that is certain enough to let go of another one of it: a
	// file that was left as current is known by its length only, until its bytes are looked at.
	const auto has_file = [&](size_t i) { return made[i] || items[i].itself || (items[i].state == State::Current && !job.replace); };
	std::set<size_t> looked_at;
	bool unproven = false;                         // an Arietta before 1.0.0 made the one that was asked about
	const auto has_its_own = [&](size_t i) {
		if (!has_file(i) || made[i] || items[i].itself || looked_at.count(i)) return has_file(i);
		Made& m = record.at(items[i].rel);
		if (!folder.as_made(items[i].rel, m)) {
			unproven = !m.proven();
			if (unproven) return false;
			items[i].state = State::Foreign;
			report.notes.push_back(items[i].row->ref().label() + ": the file there is not the one made here any more, and is left as it is");
			return false;
		}
		looked_at.insert(i);
		return true;
	};
	const auto failed = [&](size_t q, const std::string& why, bool changed = false) {
		Item& item = items[todo[q]];
		if (!results[q].sum.empty()) folder.discard(tracks[q].work, results[q].sum);
		if (changed) {
			item.state = State::Foreign;
			++report.kept;
			report.notes.push_back(item.row->ref().label() + ": " + why);
		} else {
			report.problems.emplace_back(item.row->ref().label(), why.empty() ? "could not be converted" : why);
		}
	};
	// These get their places, all or none; false: one of them cannot, and is out of it.
	const auto put = [&](std::vector<size_t>& group) {
		std::vector<ConvertFolder::Step> steps;
		for (const size_t q : group) {
			const Item& item = items[todo[q]];
			ConvertFolder::Step step{item.rel, tracks[q].work, {}, item.was};
			step.made.key = item.key;
			step.made.origin = as_read(item);
			step.made.size = fs::file_size(tracks[q].work, e);
			step.made.sum = results[q].sum;
			step.made.owners = item.was_for;
			step.made.owners.insert(item.owners.begin(), item.owners.end());
			steps.push_back(std::move(step));
		}
		const ConvertFolder::Answer a = folder.put(steps);
		if (a.kind != ConvertFolder::Answer::Done) {
			failed(group[a.which], a.why, a.kind == ConvertFolder::Answer::Changed);
			group.erase(group.begin() + (std::ptrdiff_t)a.which);
			return false;
		}
		for (const size_t q : group) {
			const Item& item = items[todo[q]];
			made[todo[q]] = true;
			++report.made;
			report.music_seconds += results[q].seconds;
			for (const std::string& n : results[q].notes) report.notes.push_back(item.row->ref().label() + ": " + n);
		}
		return true;
	};
	const auto took = [&](size_t q, ConvertResult&& r) {
		const Item& item = items[todo[q]];
		results[q] = std::move(r);
		if (!results[q].ok) {
			failed(q, results[q].problem);
		} else if (stamps_of(item.row->path, item.track.picture) != item.stamps) {
			failed(q, "its music or its picture was changed meanwhile: it is made the next time");
		} else if (std::set<size_t> others = displaced(item); !others.empty()) {
			waiting.emplace(q, std::move(others));
		} else {
			std::vector<size_t> one = {q};
			put(one);
		}
		++said.done;
		said.current = item.row->title;
		if (progress) progress(said);
	};
	if (!questions.empty()) {
		std::vector<bool> answered(questions.size(), false);
		ProbePool::Options pool_options;
		pool_options.helper = job.helper;
		pool_options.workers = job.workers != 0 ? job.workers : std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
		pool_options.write_in = {job.folder};   // the files it makes, and nowhere else
		ProbePool pool(pool_options);
		if (pool.isolated()) {
			complete = pool.ask_all(
			    questions,
			    [&](size_t q, std::string&& answer, const std::string& problem) {
				    ConvertResult r;
				    answered[q] = true;
				    if (!problem.empty()) r.problem = problem == "reading this file made the reader crash" ? "converting this track made the helper crash"
				                                      : problem == "reading this file took too long"      ? "converting this track took too long"
				                                                                                          : problem;
				    else unpack(answer, r);
				    if (!problem.empty()) folder.discard(tracks[q].work, {});       // what it had written when it ended
				    took(q, std::move(r));
			    },
			    job.cancelled,
			    [](std::string_view answer) {
				    ConvertResult r;
				    return unpack(answer, r);
			    },
			    &seconds);
			// Stopped: what the helpers were writing is left where they were ended.
			for (size_t q = 0; q < todo.size() && !complete; ++q)
				if (!answered[q]) folder.discard(tracks[q].work, {});
		} else {
			// No helper: converted here. A file that crashes its decoder then crashes this program.
			for (size_t q = 0; q < tracks.size() && complete; ++q) {
				ConvertResult r = convert_track(tracks[q], job.options, job.cancelled);
				if (job.cancelled && job.cancelled()) folder.discard(tracks[q].work, r.sum), complete = false;
				else took(q, std::move(r));
			}
		}
		report.cancelled = !complete;
	}
	if (!complete)
		for (const auto& [q, others] : waiting) folder.discard(tracks[q].work, results[q].sum);
	while (complete && !waiting.empty()) {
		std::map<size_t, size_t> comes;            // by the track: the finished file that waits
		for (const auto& [q, others] : waiting) comes[todo[q]] = q;
		unproven = false;
		const auto in_vain = std::find_if(waiting.begin(), waiting.end(), [&](const auto& w) {
			return std::any_of(w.second.begin(), w.second.end(), [&](size_t i) { return !comes.count(i) && !has_its_own(i); });
		});
		if (in_vain != waiting.end()) {
			const size_t q = in_vain->first;
			waiting.erase(in_vain);
			failed(q, unproven ? "the file under its name there is the only one of another track that is certain (an Arietta before 1.0.0 made the other): it is left, and \"made again\" both get their own"
			                   : "the file under its name there is the only one of another track, which could not be made under its own: both are left as they are");
			continue;
		}
		// One that waits for nobody any more; else all those that wait for each other (a ring of names).
		const auto free = std::find_if(waiting.begin(), waiting.end(), [&](const auto& w) { return std::none_of(w.second.begin(), w.second.end(), [&](size_t i) { return comes.count(i) > 0; }); });
		std::vector<size_t> group = {(free != waiting.end() ? free : waiting.begin())->first};
		for (size_t at = 0; at < group.size(); ++at)
			for (const size_t i : waiting.at(group[at]))
				if (const auto other = comes.find(i); other != comes.end() && std::find(group.begin(), group.end(), other->second) == group.end()) group.push_back(other->second);
		std::map<size_t, std::set<size_t>> apart;
		for (const size_t q : group) apart.insert(waiting.extract(q));
		if (!put(group))
			for (const size_t q : group) waiting.insert(apart.extract(q));
	}

	// The folder's record: what was made is in it. A file that failed or was not got to keeps what the record said
	// of it, so that it is made at the next try.
	const auto still_ours = [&](const Item& item) {
		if (item.state == State::Current && !job.replace) {
			Made& m = record.at(item.rel);
			m.key = item.key;
			m.origin = m.origin.music != item.origin.music ? as_read(item) : item.origin;
			m.owners.insert(item.owners.begin(), item.owners.end());
		} else if (item.state == State::Foreign || (item.state == State::Library && !item.unsure)) {
			// Changed since it was made, or a track of the library in its own right by now: not the converter's
			// any more, whatever size it may have one day. (What it was made from is kept, so that another
			// edition goes on leaving the name to it.)
			if (const auto old = record.find(item.rel); old != record.end()) old->second.not_ours();
		}
	};
	std::set<std::string> wanted;
	for (const Item& item : items) wanted.insert(item.rel);
	// Tracks that could not be made, or whose place another file has: whatever else the folder has of them (under
	// the name they had, or as another kind of file) is all there is, and stays until there is better.
	std::map<size_t, std::string> stands_in;       // for a track that has no file of its own: the one that is there
	std::set<std::string> needed;
	bool old_ones = false;                         // files are there of which nobody knows what they are
	bool all_there = true;
	for (size_t i = 0; i < items.size(); ++i) all_there = all_there && has_file(i);
	for (const auto& [rel, m] : record) {
		if (all_there && !p.leaves.count(rel)) continue;
		if (m.key == kPlaylistKey || !fs::exists(folder.at(rel), e)) continue;
		if (!m.origin.known() && !wanted.count(rel)) old_ones = true;
		for (const int64_t id : p.tracks_of(m.origin)) {
			const size_t i = p.item_of.at(id);
			if (items[i].rel == rel || (p.leaves.count(rel) ? has_its_own(i) : has_file(i))) continue;
			needed.insert(rel);
			if (!stands_in.count(i) && folder.as_made(rel, m)) stands_in.emplace(i, rel);      // (not a file that came in its place)
		}
	}
	for (size_t i = 0; i < items.size(); ++i)
		if (!made[i]) still_ours(items[i]);
	// (Where there was nothing to make, nobody has asked yet.)
	if (complete && job.cancelled && job.cancelled()) complete = false, report.cancelled = true;
	if (job.in_step && complete) {
		Alike alike;
		Originals originals(library);
		for (const Item& item : items) alike.add(item.rel);
		std::vector<std::string> away, spelt;
		std::vector<std::set<std::string>> owners;
		size_t unsure = 0;
		for (auto& [rel, m] : record) {
			if (needed.count(rel) || wanted.count(rel)) continue;
			std::set<std::string> others;
			for (const std::string& o : m.owners)
				if (!p.owners.count(o)) others.insert(o);
			if (others.size() == m.owners.size()) continue;
			m.owners.swap(others);
			if (!m.owners.empty()) continue;
			// Made for this alone, and no longer part of it: removed, with the folders it leaves empty. (One
			// that stays keeps its line, which says what it was made from.)
			// (Looked at again: hours may have passed. But only what was to go before anything was written, since
			// the library does not know yet what the files are that were.)
			if (!alike.same_file(job.folder, rel).empty()) spelt.push_back(rel);
			else if (!m.proven() && fs::exists(folder.at(rel), e) && fs::file_size(folder.at(rel), e) == m.size) ++unsure;
			else if (p.leaves.count(rel) && goes(library, originals, job.folder, alike, rel, m)) away.push_back(rel), owners.push_back(std::move(others));
		}
		for (const std::string& rel : spelt) record.erase(rel);
		const std::vector<bool> gone = folder.take_away(away);
		for (size_t i = 0; i < away.size(); ++i) {
			if (gone[i]) ++report.removed;
			else if (const auto stays = record.find(away[i]); stays != record.end() && stays->second.proven()) stays->second.owners = owners[i];    // (at the next try)
		}
		if (unsure > 0)
			report.notes.push_back(std::to_string(unsure) + (unsure == 1 ? " file is no longer part of this, and stays: an Arietta before 1.0.0 made it, and nothing shows whether it was changed since"
			                                                             : " files are no longer part of this, and stay: an Arietta before 1.0.0 made them, and nothing shows whether they were changed since"));
	}
	if (!job.playlist.empty() && complete) {
		PlaylistFile list;
		list.name = job.playlist;
		bool one_lacks = false;
		for (const size_t i : p.order) {
			const Item& item = items[i];
			const auto instead = stands_in.find(i);
			const std::string file = !has_file(i) && instead != stands_in.end() ? folder.at(instead->second) : item.out;
			// (Under its name there may still be what another track of the job had there.)
			const auto there = record.find(item.rel);
			const bool another = !has_file(i) && instead == stands_in.end() && there != record.end() && there->second.origin.known() && !there->second.origin.same(item.origin) &&
			                     fs::file_size(item.out, e) == there->second.size;
			if (another || !fs::exists(file, e)) {
				one_lacks = true;
				continue;
			}
			PlaylistFileEntry entry;
			entry.ref.path = file;
			const std::string& artist = item.row->artist;
			entry.title = artist.empty() ? item.row->title : artist + " - " + item.row->title;
			entry.seconds = item.row->seconds;
			list.entries.push_back(std::move(entry));
		}
		// Its name, or "Name (2)" and so on where a file of that name is there that was not made here
		// as it is now (the listener's own playlist on a phone or a card): that is never written over.
		const std::string text = format_m3u(list, job.folder);
		ConvertFolder::Step step;
		const Made* before = nullptr;
		for (int n = 1;; ++n) {
			step.rel = with_number(safe_file_name(job.playlist) + ".m3u8", n);
			if (!fs::exists(fs::symlink_status(folder.at(step.rel), e))) break;
			const auto there = record.find(step.rel);
			if (there == record.end() || there->second.key != kPlaylistKey || !is_a_file(folder.at(step.rel))) continue;
			before = &there->second;
			step.was = before->proven() ? before->sum : kKept;
			if (before->proven() ? folder.as_made(step.rel, *before) : fs::file_size(folder.at(step.rel), e) == before->size) break;
			before = nullptr;
			step.was.clear();
		}
		const std::string file = folder.at(step.rel);
		std::string why;
		if (before && one_lacks && old_ones) {
			// Which of the files there are the tracks that are away nobody knows; the list there may.
			report.playlist_file = file;
			report.notes.push_back(job.playlist + ": not every track is there now, and files an Arietta before 0.6.4 made may be those: the playlist is left as it is");
		} else if (!folder.write(text, step, why)) {
			report.problems.emplace_back(job.playlist, "the playlist could not be written (" + why + ")");
		} else if (step.made.key = kPlaylistKey; before && sum_of(file) == step.made.sum) {
			folder.discard(step.work, step.made.sum);           // the same as it is there
			record[step.rel] = step.made;
			report.playlist_file = file;
		} else if (const ConvertFolder::Answer a = folder.put({step}); a.kind == ConvertFolder::Answer::Done) {
			report.playlist_file = file;                             // (no owners: nothing in step removes it)
		} else {
			folder.discard(step.work, step.made.sum);
			report.problems.emplace_back(job.playlist, "the playlist could not be written (" + a.why + ")");
		}
	}
	if (std::string error; !folder.close(error)) report.problems.emplace_back(job.folder, error);
	report.notes.insert(report.notes.end(), folder.notes.begin(), folder.notes.end());
	if (new_folder) fs::remove(job.folder, e);     // (where nothing came of it)
	return report;
}

}  // namespace arietta
