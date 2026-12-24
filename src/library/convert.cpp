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
#include <fstream>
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
#include "engine/m3u.h"
#include "engine/numbers.h"
#include "engine/processor.h"
#include "engine/version.h"
#include "library/checked_stream.h"
#include "library/cover.h"
#include "library/file_swap.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/tags.h"
#include "library/text.h"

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
		if (k == keys().end() || n.value.empty()) continue;
		const TagLib::String key(k->key, TagLib::String::UTF8);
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

void put_tags(const std::string& path, const ConvertTrack& job, EncodeAs as, bool level_kept, bool same_audio) {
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
	CheckedStream stream(path);                    // TagLib's own would pass over what a full disk did not take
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
	const std::string work = working_copy_name(job.out);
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
		std::unique_ptr<Encoder> encoder = std::make_unique<Encoder>(work, in, EncodeOptions{options.as, options.kbps});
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
		put_tags(work, job, options.as, level_kept, same_audio);
		std::error_code e;
		fs::rename(work, job.out, e);
		if (e) throw std::runtime_error("the new file could not be put in its place (" + e.message() + ")");
		result.seconds = (double)frames / in.rate;
		result.made = converted_label(in, options);
		result.ok = true;
	} catch (const std::exception& e) {
		result.problem = e.what();
		std::error_code ignored;
		fs::remove(work, ignored);
	}
	return result;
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

const char* const kRecord = ".arietta-converted";
const char* const kRecordHead = "arietta-converted 1";

// Which music a file was made from, whatever its names and choices: the library's track ("7@1700000000",
// its number and when it was added), its place on the disk, the music itself (its signature). Any of
// them alike is the same track: one renamed in the library, one replaced by a better file at its
// place, a library made anew. None of them: another edition with the same names, say.
//
// That does not say that it is the same recording. Where a file is gone, a scan gives its number to
// another it takes for the same one moved (the same names and length), be it another rip or the very file
// that was made from it; and at its place there may be another file by now. (Some kinds of file have another
// signature once their tags are changed; that counts as another recording as well, for want of knowing.)
struct Origin {
	std::string track, place, music;   // empty: not known
	bool known() const { return !track.empty() || !place.empty() || !music.empty(); }
	bool same(const Origin& o) const { return (!track.empty() && track == o.track) || (!place.empty() && place == o.place) || (!music.empty() && music == o.music); }
	bool same_recording(const Origin& o) const { return music.empty() || o.music.empty() ? !place.empty() && place == o.place : music == o.music; }
};

// A file the converter made in the folder, as the folder's record has it.
struct Made {
	std::string key;                   // what it was made from, and how
	uintmax_t size = 0;                // the file as it was made (its time is no help on FAT)
	std::set<std::string> owners;
	Origin origin;                     // unknown for what an Arietta before 0.6.4 made
};
using Record = std::map<std::string, Made>;     // by the file's path inside the folder
constexpr uintmax_t kNoSize = (uintmax_t)-1;      // no file's: what is there is not the converter's any more
constexpr const char* kPlaylistKey = "playlist";  // the key of a playlist the converter wrote
constexpr const char* kFrom = "from";             // marks a file's second line, with its origin

std::string escaped(const std::string& text) {
	std::string out;
	for (const char c : text) {
		if (c == '\\') out += "\\\\";
		else if (c == '\t') out += "\\t";
		else if (c == '\n') out += "\\n";
		else if (c == '\r') out += "\\r";
		else if (c == ',') out += "\\c";
		else out += c;
	}
	return out;
}

std::string unescaped(std::string_view text) {
	std::string out;
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] != '\\' || i + 1 == text.size()) {
			out += text[i];
			continue;
		}
		const char n = text[++i];
		out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n == 'c' ? ',' : n;
	}
	return out;
}

std::vector<std::string_view> split(std::string_view text, char at) {
	std::vector<std::string_view> parts;
	for (;;) {
		const size_t cut = text.find(at);
		parts.push_back(text.substr(0, cut));
		if (cut == std::string_view::npos) return parts;
		text.remove_prefix(cut + 1);
	}
}

// A path inside the folder, as the converter names them: nothing that leads out of it or names
// another drive or a stream of a file (the record lies on a card anybody may have written to).
bool inside_path(const std::string& rel) {
	if (rel.empty() || rel.front() == '/' || rel.find_first_of("\\:") != std::string::npos) return false;
	for (const std::string_view part : split(rel, '/'))
		if (part.empty() || part == "." || part == "..") return false;
	return true;
}

Record read_record(const std::string& folder) {
	Record record;
	std::ifstream in(fs::path(folder) / kRecord, std::ios::binary);
	std::string line;
	if (!in || !std::getline(in, line) || line != kRecordHead) return record;
	while (std::getline(in, line)) {
		const std::vector<std::string_view> f = split(line, '\t');
		if (f.size() == 5 && f[1] == kFrom) {
			// Behind the file's own line, and passed over by an Arietta before 0.6.4, which knows lines of four parts.
			if (const auto made = record.find(unescaped(f[0])); made != record.end()) made->second.origin = {std::string(f[2]), std::string(f[3]), std::string(f[4])};
			continue;
		}
		if (f.size() != 4) continue;
		const std::string rel = unescaped(f[0]);
		Made made;
		made.key = std::string(f[1]);
		const auto [end, fault] = std::from_chars(f[2].data(), f[2].data() + f[2].size(), made.size);
		if (fault != std::errc() || end != f[2].data() + f[2].size() || made.key.empty() || !inside_path(rel)) continue;
		if (!f[3].empty())
			for (const std::string_view owner : split(f[3], ','))
				if (!owner.empty()) made.owners.insert(unescaped(owner));
		record[rel] = std::move(made);
	}
	return record;
}

bool write_record(const std::string& folder, const Record& record, std::string& error) {
	const fs::path file = fs::path(folder) / kRecord;
	std::error_code e;
	if (record.empty()) {
		fs::remove(file, e);
		return true;
	}
	std::string text = std::string(kRecordHead) + "\n";
	for (const auto& [rel, made] : record) {
		text += escaped(rel) + "\t" + made.key + "\t" + std::to_string(made.size) + "\t";
		bool first = true;
		for (const std::string& owner : made.owners) {
			if (!first) text += ',';
			text += escaped(owner);
			first = false;
		}
		text += "\n";
		if (const Origin& o = made.origin; o.known()) text += escaped(rel) + "\t" + kFrom + "\t" + o.track + "\t" + o.place + "\t" + o.music + "\n";
	}
	const fs::path work = fs::path(folder) / (std::string(kRecord) + ".writing");
	FILE* out = std::fopen(work.string().c_str(), "wb");
	bool ok = out && std::fwrite(text.data(), 1, text.size(), out) == text.size();
	if (out && std::fclose(out) != 0) ok = false;
	if (ok) fs::rename(work, file, e);
	if (!ok || e) {
		error = "the folder's record of what was made in it could not be written (" + (e ? e.message() : std::string(std::strerror(errno))) + ")";
		fs::remove(work, e);
		return false;
	}
	return true;
}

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

// Where the music is now that files here were made from.
class Originals {
public:
	explicit Originals(Library& library) : library_(library) {}
	// Whether the recording is on the disk, in another file than this one that was made from it: then this one can go.
	bool there(const Origin& o, const std::string& file) {
		TrackRow t;
		if (row_of(o, t))
			if (const std::string signature = library_.signature_of(t.id); origin_of(t, signature).same_recording(o) && is_other_file(t.path, file) && is_still(t.path, signature)) return true;
		const auto [path, signature, now] = at_its_place(o);
		return now.same_recording(o) && is_other_file(path, file) && is_still(path, signature);
	}
	// Whether a file holds the music it had when the library read it (there need not have been a scan since).
	bool is_still(const std::string& path, const std::string& signature) {
		if (signature.empty()) return true;                // read before there were any: its place is all there is to go by
		const auto [it, fresh] = still_.try_emplace(path);
		if (fresh) it->second = file_signature(path, signature_kind(signature)) == signature;
		return it->second;
	}
	// Whether the library has the track still, be it on a disk that is not connected now.
	bool kept(const Origin& o) {
		TrackRow t;
		std::error_code e;
		return (row_of(o, t) && (t.present || fs::exists(t.path, e))) || at_its_place(o).origin.known();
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
	};
	Place at_its_place(const Origin& o) {
		if (o.place.empty()) return {};
		if (!looked_) {
			looked_ = true;
			library_.each_track([&](const TrackRef& ref, const std::string& signature) {
				Origin now = origin_of(ref, signature);
				const std::string place = now.place;
				places_.try_emplace(place, Place{ref.path, signature, std::move(now)});
			});
		}
		const auto found = places_.find(o.place);
		return found == places_.end() ? Place() : found->second;
	}
	Library& library_;
	std::set<std::string> leaving_;
	bool looked_ = false;
	std::unordered_map<std::string, Place> places_;
	std::unordered_map<std::string, bool> still_;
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

enum class State { Fresh, Outdated, Current, Foreign, Library };

struct Item {
	const TrackRow* row = nullptr;
	std::string rel, out;
	std::set<std::string> owners;
	std::set<std::string> was_for;     // what the file it takes the place of was there for
	ConvertTrack track;
	std::string key;
	Origin origin;
	State state = State::Fresh;
	bool unsure = false;               // left alone since nobody knows what it was made from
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

// "Folder/01 Title (2).flac" as "Folder/01 Title.flac" and 2; 1 for a name without a number.
std::pair<std::string, int> without_number(const std::string& rel) {
	const size_t dot = rel.rfind('.'), open = rel.rfind(" (", dot);
	int n = 0;
	if (dot == std::string::npos || open == std::string::npos || dot < open + 4 || rel[dot - 1] != ')') return {rel, 1};
	const auto [end, fault] = std::from_chars(rel.data() + open + 2, rel.data() + dot - 1, n);
	if (fault != std::errc() || end != rel.data() + dot - 1 || n < 2) return {rel, 1};
	return {rel.substr(0, open) + rel.substr(dot), n};
}

// The first name, without its number, is what this one is, but for capitals.
bool is_name_of(const std::string& first, const std::string& rel) { return upper(rel) == upper(first) || upper(without_number(rel).first) == upper(first); }

bool makes(State state, bool replace) {
	return state == State::Fresh || state == State::Outdated || (replace && state != State::Library);
}

struct Planned {
	std::map<int64_t, TrackRow> rows;
	std::vector<Item> items;
	std::vector<size_t> order;                   // the job's tracks as items (a track twice is one file)
	std::set<std::string> owners;                // what the job is for
	std::set<std::string> leaves;                // the record's files that go in step
	Record record;
	ConvertPlan plan;
};

// Whether a file made here for this job alone, and no longer part of it, goes in step: it is there and as it was
// made, is not one the job wants under another spelling, and cannot be the only recording left (the library's
// own by now, and what it was made from is gone, or nobody knows what that was).
bool goes(Library& library, Originals& originals, const std::string& folder, const Alike& wanted, const std::string& rel, const Made& made) {
	const std::string file = (fs::path(folder) / rel).generic_string();
	std::error_code e;
	return fs::exists(file, e) && fs::file_size(file, e) == made.size && wanted.same_file(folder, rel).empty() && (!in_library(library, file) || originals.there(made.origin, file));
}

Planned plan_job(Library& library, const ConvertJob& job) {
	Planned p;
	const EncodeKind& kind = encode_kind(job.options.as);
	for (TrackRow& t : library.tracks(job.tracks)) p.rows.emplace(t.id, std::move(t));
	p.record = read_record(job.folder);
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
	for (const auto& [rel, made] : p.record) {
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
	std::unordered_multimap<std::string, int64_t> known_by;     // by each part of their origins
	for (const auto& [id, t] : p.rows) {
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
	// The tracks of this job that are the music of a file.
	const auto tracks_of = [&](const Origin& o) {
		std::set<int64_t> ids;
		for (const std::string& part : {"t" + o.track, "p" + o.place, "m" + o.music})
			if (const auto [from, to] = known_by.equal_range(part); part.size() > 1)
				for (auto it = from; it != to; ++it) ids.insert(it->second);
		return ids;
	};
	Originals originals(library);
	std::vector<std::pair<Origin, std::set<std::string>>> handed_on;     // files whose name another track gets, and what they were for
	std::map<int64_t, size_t> item_of;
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
		std::string keyed, key, legacy;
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
		};
		item.origin = origin;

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
			if (made.key == key || made.key == legacy) return Use::Own;
			const bool own = in_library(library, name.out), same = from.same_recording(origin);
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
			if (!from.known()) return Use::Free;
			if (from.same(origin)) return Use::Own;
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
			if (name.there) name.entry = p.record.count(name.rel) ? name.rel : recorded.same_file(job.folder, name.rel);
			if (name.itself) return Use::Own;
			const auto made = p.record.find(name.entry);
			if (made != p.record.end()) return use_of(name, made->second);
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
			auto moved = p.record.extract(its.entry);
			moved.key() = item.rel;
			p.record.insert(std::move(moved));
		}
		c.out = item.out;
		keys_at(item.rel);
		item.key = key;
		const auto made = p.record.find(item.rel);
		// A file of the library's own music is never written over, whatever is asked: the place
		// chosen may be the music folder, laid out as the converter lays its files out, and then
		// the file a track is made into is the very file it is made from, or another copy of it.
		// The very file: also where the converter made it once, from music that is gone since.
		if (!its.there) item.state = State::Fresh;
		else if (its.itself || its.left) item.state = State::Library, item.unsure = !its.itself;
		else if (made == p.record.end() || fs::file_size(item.out, e) != made->second.size) item.state = in_library(library, item.out) ? State::Library : State::Foreign;  // not made here, or changed since
		else item.state = (made->second.key == item.key || made->second.key == legacy) ? State::Current : State::Outdated;
		switch (item.state) {
		case State::Fresh: ++p.plan.fresh; break;
		case State::Outdated: ++p.plan.outdated; break;
		case State::Current: ++p.plan.current; break;
		case State::Foreign: ++p.plan.foreign; break;
		case State::Library: ++p.plan.library; break;
		}
		if (made != p.record.end()) {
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
		for (const auto& [rel, made] : p.record) {
			if (wanted.count(rel)) continue;
			bool theirs = false, others = false;
			for (const std::string& o : made.owners) (p.owners.count(o) ? theirs : others) = true;
			if (theirs && !others && goes(library, originals, job.folder, alike, rel, made)) {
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

ConvertPlan convert_plan(Library& library, const ConvertJob& job) {
	return plan_job(library, job).plan;
}

ConvertReport convert_tracks(Library& library, const ConvertJob& job, const std::function<void(const ConvertProgress&)>& progress) {
	ConvertReport report;
	Planned p = plan_job(library, job);
	std::vector<Item>& items = p.items;

	ConvertProgress said;
	said.total = items.size();
	std::vector<size_t> todo;
	std::vector<std::string> questions;
	std::vector<double> seconds;
	std::vector<ConvertTrack> tracks;
	Neighbours neighbours(library);
	for (size_t i = 0; i < items.size(); ++i) {
		Item& item = items[i];
		if (!makes(item.state, job.replace)) {
			++report.kept;
			if (item.state == State::Library) ++report.library;
			++said.done;
			continue;
		}
		std::error_code e;
		if (!fs::exists(item.row->path, e)) {
			// (Not left to the helper: in a folder of the library this very job may write another track there first.)
			report.problems.emplace_back(item.row->ref().label(), "its file is not there");
			++said.done;
			continue;
		}
		fs::create_directories(fs::path(item.out).parent_path(), e);
		if (e) {
			report.problems.emplace_back(item.row->ref().label(), "the folder " + fs::path(item.out).parent_path().generic_string() + " could not be made (" + e.message() + ")");
			++said.done;
			continue;
		}
		todo.push_back(i);
		neighbours.put(*item.row, item.track);
		questions.push_back(convert_question(item.track, job.options));
		// Decoding and encoding a whole track: four times its length is slow, not hung.
		seconds.push_back(std::max(120.0, item.row->seconds * 4 + 60));
		tracks.push_back(item.track);
	}
	if (progress) progress(said);

	std::vector<bool> made(items.size(), false);
	const auto took = [&](size_t q, ConvertResult&& r) {
		const Item& item = items[todo[q]];
		if (r.ok) {
			++report.made;
			made[todo[q]] = true;
			report.music_seconds += r.seconds;
			for (const std::string& n : r.notes) report.notes.push_back(item.row->ref().label() + ": " + n);
		} else {
			report.problems.emplace_back(item.row->ref().label(), r.problem.empty() ? "could not be converted" : r.problem);
		}
		++said.done;
		said.current = item.row->title;
		if (progress) progress(said);
	};
	bool complete = true;
	if (!questions.empty()) {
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
				    if (!problem.empty()) r.problem = problem == "reading this file made the reader crash" ? "converting this track made the helper crash"
				                                      : problem == "reading this file took too long"      ? "converting this track took too long"
				                                                                                          : problem;
				    else unpack(answer, r);
				    if (!r.ok && !problem.empty()) {
					    std::error_code ignored;
					    fs::remove(working_copy_name(items[todo[q]].out), ignored);
				    }
				    took(q, std::move(r));
			    },
			    job.cancelled,
			    [](std::string_view answer) {
				    ConvertResult r;
				    return unpack(answer, r);
			    },
			    &seconds);
		} else {
			// No helper: converted here. A file that crashes its decoder then crashes this program.
			for (size_t q = 0; q < tracks.size() && complete; ++q) {
				ConvertResult r = convert_track(tracks[q], job.options, job.cancelled);
				if (job.cancelled && job.cancelled()) complete = false;
				else took(q, std::move(r));
			}
		}
	}
	report.cancelled = !complete;

	// The folder's record: what was made and what for. A file that failed or was not got to keeps
	// what the record said of it, so that it is made at the next try.
	Record& record = p.record;
	for (size_t i = 0; i < items.size(); ++i) {
		const Item& item = items[i];
		if (made[i]) {
			Made m;
			m.key = item.key;
			// (By what was read, which a file changed since the last scan is not known by yet.)
			const std::string known = library.signature_of(item.row->id);
			m.origin = known.empty() ? item.origin : origin_of(*item.row, file_signature(item.row->path, signature_kind(known)));
			std::error_code e;
			m.size = fs::file_size(item.out, e);
			m.owners = item.was_for;
			m.owners.insert(item.owners.begin(), item.owners.end());
			record[item.rel] = std::move(m);
		} else if (item.state == State::Current && !job.replace) {
			record[item.rel].key = item.key;
			record[item.rel].origin = item.origin;
			record[item.rel].owners.insert(item.owners.begin(), item.owners.end());
		} else if (item.state == State::Foreign || (item.state == State::Library && !item.unsure)) {
			// Changed since it was made, or a track of the library in its own right by now: not the converter's
			// any more, whatever size it may have one day. (What it was made from is kept, so that another
			// edition goes on leaving the name to it.)
			if (const auto old = record.find(item.rel); old != record.end()) old->second.size = kNoSize;
		}
	}
	if (job.in_step && complete) {
		std::set<std::string> wanted;
		Alike alike;
		Originals originals(library);
		for (const Item& item : items) wanted.insert(item.rel), alike.add(item.rel);
		for (auto it = record.begin(); it != record.end();) {
			Made& m = it->second;
			bool theirs = false;
			for (auto o = m.owners.begin(); o != m.owners.end();) {
				if (!wanted.count(it->first) && p.owners.count(*o)) {
					theirs = true;
					o = m.owners.erase(o);
				} else {
					++o;
				}
			}
			if (!theirs || !m.owners.empty()) {
				++it;
				continue;
			}
			// Made for this alone, and no longer part of it: removed, with the folders it leaves empty. (One
			// that stays keeps its line, which says what it was made from.)
			const fs::path file = fs::path(job.folder) / it->first;
			std::error_code e;
			const bool other_spelling = !alike.same_file(job.folder, it->first).empty();
			// (Looked at again: hours may have passed. But only what was to go before anything was written, since
			// the library does not know yet what the files are that were.)
			if (p.leaves.count(it->first) && goes(library, originals, job.folder, alike, it->first, m) && fs::remove(file, e)) {
				++report.removed;
				for (fs::path dir = fs::path(it->first).parent_path(); !dir.empty(); dir = dir.parent_path()) {
					const fs::path full = fs::path(job.folder) / dir;
					if (!fs::is_empty(full, e) || e || !fs::remove(full, e)) break;
				}
			}
			it = !other_spelling && fs::exists(file, e) ? std::next(it) : record.erase(it);
		}
	}
	std::string error;
	std::error_code e;
	if (!job.playlist.empty() && complete) {
		PlaylistFile list;
		list.name = job.playlist;
		for (const size_t i : p.order) {
			const Item& item = items[i];
			if (!fs::exists(item.out, e)) continue;
			PlaylistFileEntry entry;
			entry.ref.path = item.out;
			const std::string& artist = item.row->artist;
			entry.title = artist.empty() ? item.row->title : artist + " - " + item.row->title;
			entry.seconds = item.row->seconds;
			list.entries.push_back(std::move(entry));
		}
		// Its name, or "Name (2)" and so on where a file of that name is there that was not made here
		// as it is now (the listener's own playlist on a phone or a card): that is never written over.
		const std::string stem = safe_file_name(job.playlist);
		std::string rel;
		for (int n = 1;; ++n) {
			rel = n == 1 ? stem + ".m3u8" : stem + " (" + std::to_string(n) + ").m3u8";
			const fs::path at = fs::path(job.folder) / rel;
			if (!fs::exists(at, e)) break;
			const auto made = record.find(rel);
			if (made != record.end() && made->second.key == kPlaylistKey && fs::file_size(at, e) == made->second.size && !e) break;
		}
		const std::string file = (fs::path(job.folder) / rel).generic_string();
		if (write_m3u(file, list, &error)) {
			report.playlist_file = file;
			record[rel] = Made{kPlaylistKey, fs::file_size(file, e), {}, {}};   // no owners: nothing in step removes it
		} else {
			report.problems.emplace_back(job.playlist, "the playlist could not be written (" + error + ")");
		}
	}
	for (auto it = record.begin(); it != record.end();) {
		it = fs::exists(fs::path(job.folder) / it->first, e) ? std::next(it) : record.erase(it);
	}
	if (fs::is_directory(job.folder, e) && !write_record(job.folder, record, error)) report.problems.emplace_back(job.folder, error);
	return report;
}

}  // namespace arietta
