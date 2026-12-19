// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/convert.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>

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
#include "library/cover.h"
#include "library/file_swap.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/tags.h"

namespace arietta {

namespace fs = std::filesystem;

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

// The music's rate if the kind takes it, else half of it, a quarter ... (88.2 kHz becomes 44.1, not
// 48), else the highest rate the encoder takes under the ceiling.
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
	TagLib::FileRef ref(path.c_str(), false);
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
	bool saved;
	if (auto* mp3 = dynamic_cast<TagLib::MPEG::File*>(ref.file())) saved = mp3->save(TagLib::MPEG::File::ID3v2, TagLib::File::StripOthers, TagLib::ID3v2::v3);
	else if (auto* wav = dynamic_cast<TagLib::RIFF::WAV::File*>(ref.file())) saved = wav->save(TagLib::RIFF::WAV::File::AllTags, TagLib::File::StripOthers, TagLib::ID3v2::v3);
	else saved = ref.save();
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
		AudioFormat now = first;
		for (uint64_t round = 0;; ++round) {
			const size_t frame = now.frame_bytes() == 0 ? 1 : now.frame_bytes();
			const size_t chunk = raw.size() - raw.size() % frame;
			for (;; ++round) {
				if (cancelled && round % 16 == 0 && cancelled()) throw std::runtime_error("stopped");
				const size_t n = source->read(raw.data(), chunk);
				if (n == 0) break;
				if (stages) {
					out.clear();
					stages->process(raw.data(), n, out);
					put(out.data(), out.size());
				} else {
					put(raw.data(), n);
				}
			}
			if (stages) {
				out.clear();
				stages->finish(out);
				put(out.data(), out.size());
				note();
			}
			// Audio of another kind further on (a recording that changes its rate): brought to the same.
			double from = 0;
			if (!source->again() || !source->go_on(from)) break;
			now = source->format();
			stages = stages_for(now, target, emphasised, lossless);
			const AudioFormat next = stages ? stages->output_format() : now;
			if (!next.same_stream_format(in) || next.bits != in.bits) throw std::runtime_error("the audio changes its kind part way through in a way the converter cannot join");
		}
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

// A file the converter made in the folder, as the folder's record has it.
struct Made {
	std::string key;                   // what it was made from, and how
	uintmax_t size = 0;                // the file as it was made (its time is no help on FAT)
	std::set<std::string> owners;
};
using Record = std::map<std::string, Made>;     // by the file's path inside the folder
constexpr const char* kPlaylistKey = "playlist";  // the key of a playlist the converter wrote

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

// What a file is made from and how: the question the helper is asked (with the file's place
// inside the folder, so that the same card under another mount point is the same), and the music
// file and picture as they are now.
std::string key_of(const std::string& question, const std::string& music, const std::string& picture) {
	uint64_t hash = 14695981039346656037ull;          // FNV-1a
	const auto add = [&](std::string_view text) {
		for (const unsigned char c : text) hash = (hash ^ c) * 1099511628211ull;
		hash = (hash ^ 0xff) * 1099511628211ull;
	};
	std::error_code e;
	add(question);
	add(std::to_string(fs::file_size(music, e)));
	add(std::to_string(time_of(music)));
	if (!picture.empty()) add(std::to_string(time_of(picture)));
	char text[24];
	std::snprintf(text, sizeof text, "%016llx", (unsigned long long)hash);
	return text;
}

enum class State { Fresh, Outdated, Current, Foreign, Library };

struct Item {
	const TrackRow* row = nullptr;
	std::string rel, out;
	std::set<std::string> owners;
	ConvertTrack track;
	std::string key;
	State state = State::Fresh;
};

struct Planned {
	std::map<int64_t, TrackRow> rows;
	std::vector<Item> items;
	std::vector<size_t> order;                   // the job's tracks as items (a track twice is one file)
	std::set<std::string> owners;                // what the job is for
	Record record;
	ConvertPlan plan;
};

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
		const std::string folder = safe_file_name(artist) + "/" + safe_file_name(album);
		const std::string stem = safe_file_name(number + title, 120);
		std::string rel = folder + "/" + stem + kind.ending;
		for (int n = 2; taken.count(upper(rel)); ++n) rel = folder + "/" + stem + " (" + std::to_string(n) + ")" + kind.ending;
		taken.insert(upper(rel));

		Item item;
		item.row = &t;
		item.rel = rel;
		item.out = (fs::path(job.folder) / rel).generic_string();
		if (!owner.empty()) item.owners.insert(owner);
		ConvertTrack& c = item.track;
		c.ref = t.ref();
		c.out = item.out;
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
		ConvertTrack placed = c;
		placed.out = rel;
		// Old cards used the absolute source paths. Recognise those keys in place
		// and upgrade on the next successful sync. Keep the actual helper request
		// unchanged. Without a signature there is no safe path-independent key.
		const auto legacy = key_of(convert_question(placed, job.options), t.path, c.picture);
		item.key = legacy;
		if (const auto signature = library.signature_of(t.id); !signature.empty()) {
			placed.ref.path = signature;
			if (!c.picture.empty()) {
				auto [it, fresh] = pictures.try_emplace(c.picture);
				if (fresh) it->second = c.picture == t.path ? signature : file_signature(c.picture);
				if (!it->second.empty()) placed.picture = it->second;
			}
			item.key = "s1:" + key_of(convert_question(placed, job.options), t.path, c.picture);
		}

		std::error_code e;
		const bool there = fs::exists(item.out, e);
		const auto made = p.record.find(rel);
		if (!there) item.state = State::Fresh;
		else if (made == p.record.end() || fs::file_size(item.out, e) != made->second.size) item.state = State::Foreign;  // not made here, or changed since
		else item.state = (made->second.key == item.key || made->second.key == legacy) ? State::Current : State::Outdated;
		// A file of the library's own music is never written over, whatever is asked: the place
		// chosen may be the music folder, laid out as the converter lays its files out, and then
		// the file a track is made into is the very file it is made from, or another copy of it.
		if (item.state == State::Foreign) {
			std::error_code same;
			const fs::path real = fs::weakly_canonical(item.out, same);
			if (fs::equivalent(item.out, t.path, same) || library.holds_file(item.out) || (!real.empty() && library.holds_file(real.generic_string())))
				item.state = State::Library;
		}
		switch (item.state) {
		case State::Fresh: ++p.plan.fresh; break;
		case State::Outdated: ++p.plan.outdated; break;
		case State::Current: ++p.plan.current; break;
		case State::Foreign: ++p.plan.foreign; break;
		case State::Library: ++p.plan.library; break;
		}
		item_of.emplace(t.id, p.items.size());
		p.order.push_back(p.items.size());
		p.items.push_back(std::move(item));
	}
	p.plan.tracks = p.items.size();
	if (job.in_step) {
		std::set<std::string> wanted;
		for (const Item& item : p.items) wanted.insert(item.rel);
		for (const auto& [rel, made] : p.record) {
			if (wanted.count(rel)) continue;
			bool theirs = false, others = false;
			for (const std::string& o : made.owners) (p.owners.count(o) ? theirs : others) = true;
			std::error_code e;
			if (theirs && !others && fs::exists(fs::path(job.folder) / rel, e)) ++p.plan.removed;
		}
	}
	return p;
}

bool makes(State state, bool replace) {
	return state == State::Fresh || state == State::Outdated || (replace && state != State::Library);
}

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
	for (size_t i = 0; i < items.size(); ++i) {
		const Item& item = items[i];
		if (!makes(item.state, job.replace)) {
			++report.kept;
			if (item.state == State::Library) ++report.library;
			++said.done;
			continue;
		}
		std::error_code e;
		fs::create_directories(fs::path(item.out).parent_path(), e);
		if (e) {
			report.problems.emplace_back(item.row->ref().label(), "the folder " + fs::path(item.out).parent_path().generic_string() + " could not be made (" + e.message() + ")");
			++said.done;
			continue;
		}
		todo.push_back(i);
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
			std::error_code e;
			m.size = fs::file_size(item.out, e);
			if (const auto old = record.find(item.rel); old != record.end()) m.owners = old->second.owners;
			m.owners.insert(item.owners.begin(), item.owners.end());
			record[item.rel] = std::move(m);
		} else if (item.state == State::Current && !job.replace) {
			record[item.rel].key = item.key;
			record[item.rel].owners.insert(item.owners.begin(), item.owners.end());
		} else if (item.state == State::Foreign || item.state == State::Library) {
			record.erase(item.rel);            // not made here, or changed since: not the converter's
		}
	}
	if (job.in_step && complete) {
		std::set<std::string> wanted;
		for (const Item& item : items) wanted.insert(item.rel);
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
			// Made for this alone, and no longer part of it: removed, with the folders it leaves empty.
			const fs::path file = fs::path(job.folder) / it->first;
			std::error_code e;
			if (fs::exists(file, e) && fs::file_size(file, e) == m.size && fs::remove(file, e)) {
				++report.removed;
				for (fs::path dir = fs::path(it->first).parent_path(); !dir.empty(); dir = dir.parent_path()) {
					const fs::path full = fs::path(job.folder) / dir;
					if (!fs::is_empty(full, e) || e || !fs::remove(full, e)) break;
				}
			}
			it = record.erase(it);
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
			record[rel] = Made{kPlaylistKey, fs::file_size(file, e), {}};   // no owners: nothing in step removes it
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
