// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/tags.h"

#include "engine/level.h"
#include "engine/numbers.h"
#include "library/lyrics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <utility>

#include <aifffile.h>
#include <apefile.h>
#include <asffile.h>
#include <dsdifffile.h>
#include <dsffile.h>
#include <fileref.h>
#include <tfilestream.h>
#include <id3v2tag.h>
#include <popularimeterframe.h>
#include <flacfile.h>
#include <mp4file.h>
#include <mpcfile.h>
#include <mpegfile.h>
#include <oggflacfile.h>
#include <opusfile.h>
#include <speexfile.h>
#include <synchronizedlyricsframe.h>
#include <tpropertymap.h>
#include <trueaudiofile.h>
#include <tvariant.h>
#include <vorbisfile.h>
#include <wavfile.h>
#include <wavpackfile.h>

namespace arietta {

namespace {

std::string text(const TagLib::String& s) { return s.to8Bit(true); }

std::string trimmed(std::string s) {
	const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
	while (!s.empty() && space((unsigned char)s.back())) s.pop_back();
	size_t i = 0;
	while (i < s.size() && space((unsigned char)s[i])) ++i;
	return s.substr(i);
}

// The values of a tag, one entry each. A single value is taken apart at semicolons, and at the
// other signs given where a field is known to be written that way (genres with commas, composers
// with slashes).
std::vector<std::string> list_of(const TagLib::PropertyMap& map, const char* key, const char* also = "") {
	std::vector<std::string> out;
	const auto it = map.find(key);
	if (it == map.end()) return out;
	const std::string dividers = std::string(";") + also;
	for (const TagLib::String& value : it->second) {
		const std::string whole = text(value);
		size_t start = 0;
		for (;;) {
			const size_t at = whole.find_first_of(dividers, start);
			const std::string one = trimmed(whole.substr(start, at == std::string::npos ? std::string::npos : at - start));
			if (!one.empty() && std::find(out.begin(), out.end(), one) == out.end()) out.push_back(one);
			if (at == std::string::npos) break;
			start = at + 1;
		}
	}
	return out;
}

}  // namespace

std::vector<std::string> writers_apart(const std::vector<std::string>& names) {
	std::vector<std::string> out;
	const auto words = [](const std::string& s) {
		int n = 0;
		bool in = false;
		for (char c : s) {
			const bool space = c == ' ' || c == '\t';
			if (!space && !in) ++n;
			in = !space;
		}
		return n;
	};
	for (const std::string& name : names) {
		std::vector<std::string> parts;
		size_t start = 0;
		for (;;) {
			const size_t at = name.find(',', start);
			parts.push_back(trimmed(name.substr(start, at == std::string::npos ? std::string::npos : at - start)));
			if (at == std::string::npos) break;
			start = at + 1;
		}
		const bool apart = parts.size() > 1 && std::all_of(parts.begin(), parts.end(), [&](const std::string& p) { return words(p) >= 2; });
		if (!apart) {
			parts.clear();
			parts.push_back(name);
		}
		for (const std::string& one : parts)
			if (std::find(out.begin(), out.end(), one) == out.end()) out.push_back(one);
	}
	return out;
}

namespace {

// The first value of a tag as it is written.
std::string first_of(const TagLib::PropertyMap& map, const char* key) {
	const auto it = map.find(key);
	return it == map.end() || it->second.isEmpty() ? std::string() : trimmed(text(it->second.front()));
}

// The tag as one line: its only value as written, or several joined.
std::string line_of(const TagLib::PropertyMap& map, const char* key) {
	const auto it = map.find(key);
	if (it == map.end()) return {};
	std::string out;
	for (const TagLib::String& value : it->second) {
		const std::string one = trimmed(text(value));
		if (!one.empty()) out += (out.empty() ? "" : ", ") + one;
	}
	return out;
}

// "3", "3/12", "03 of 12": the number and, if written, the total.
void number_of(const std::string& value, int& number, int& total) {
	const char* p = value.c_str();
	char* end = nullptr;
	const long n = std::strtol(p, &end, 10);
	if (end != p && n > 0 && n < 100000) number = (int)n;
	while (*end && !std::isdigit((unsigned char)*end)) ++end;
	if (*end) {
		const long t = std::strtol(end, nullptr, 10);
		if (t > 0 && t < 100000) total = (int)t;
	}
}

Tags::Gain gain_of(const TagLib::PropertyMap& map, const char* gain_key, const char* peak_key) {
	Tags::Gain g;
	const std::string gain = first_of(map, gain_key);
	if (!gain.empty()) {
		size_t used = 0;
		const double db = parse_number(gain, 0, &used);          // "-6.48 dB": with a point, whatever the computer's own way with numbers
		if (used > 0 && believable_gain(db)) {
			g.known = true;
			g.db = db;
		}
	}
	const std::string peak = first_of(map, peak_key);
	if (g.known && !peak.empty()) g.peak = believable_peak(parse_number(peak), g.db);
	return g;
}

std::string joined(const std::vector<std::string>& names) {
	std::string out;
	for (const std::string& n : names) out += (out.empty() ? "" : ", ") + n;
	return out;
}

// The keys that have a field of their own. Everything else goes to `other`.
const char* const kOwn[] = {
	"TITLE", "TITLESORT", "SUBTITLE", "ARTIST", "ARTISTS", "ARTISTSORT", "ALBUM", "ALBUMSORT", "ALBUMARTIST", "ALBUMARTISTSORT", "ALBUM ARTIST",
	"COMPOSER", "GENRE", "CONDUCTOR", "LYRICIST", "WORK", "MOVEMENTNAME", "MOVEMENT", "MOVEMENTNUMBER", "MOVEMENTCOUNT", "MOVEMENTTOTAL", "DATE", "ORIGINALDATE",
	"ORIGINALYEAR", "TRACKNUMBER", "TRACKTOTAL", "TOTALTRACKS", "DISCNUMBER", "DISCTOTAL", "TOTALDISCS", "DISCSUBTITLE", "COMPILATION", "LABEL", "ORGANIZATION",
	"CATALOGNUMBER", "COMMENT", "LYRICS", "UNSYNCEDLYRICS", "UNSYNCED LYRICS", "SYNCEDLYRICS", "MUSICBRAINZ_TRACKID", "MUSICBRAINZ_RELEASETRACKID", "MUSICBRAINZ_ALBUMID", "MUSICBRAINZ_RELEASEGROUPID", "ISRC",
	"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK", "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK", "R128_TRACK_GAIN", "R128_ALBUM_GAIN", "RATING", "FMPS_RATING",
};


// The ID3v2 tag of a file, for the kinds of file that carry one.
TagLib::ID3v2::Tag* id3_of(TagLib::File* file) {
	using namespace TagLib;
	if (auto* f = dynamic_cast<MPEG::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<RIFF::WAV::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<RIFF::AIFF::File*>(file)) return f->hasID3v2Tag() ? f->tag() : nullptr;
	if (auto* f = dynamic_cast<DSF::File*>(file)) return f->tag();
	if (auto* f = dynamic_cast<DSDIFF::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<TrueAudio::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<FLAC::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	return nullptr;
}

// ID3's frame for words with times ("SYLT"), as the text with times that .lrc files hold. The
// frame gives pieces of text with a time each; a piece may be a line, or a syllable, with the
// line breaks written into the pieces. Times count milliseconds or, rarely, frames of MPEG
// audio, which are as long as the kind of stream makes them.
std::string timed_lyrics_of(TagLib::File* file) {
	using namespace TagLib;
	ID3v2::Tag* tag = id3_of(file);
	if (!tag) return {};
	double frame_seconds = 0;
	if (auto* mpeg = dynamic_cast<MPEG::File*>(file)) {
		if (const MPEG::Properties* p = mpeg->audioProperties(); p && p->sampleRate() > 0) {
			const int samples = p->layer() == 1 ? 384 : p->layer() == 2 || p->version() == MPEG::Header::Version1 ? 1152 : 576;
			frame_seconds = (double)samples / p->sampleRate();
		}
	}
	for (const ID3v2::Frame* frame : tag->frameList("SYLT")) {
		const auto* sylt = dynamic_cast<const ID3v2::SynchronizedLyricsFrame*>(frame);
		if (!sylt) continue;
		// Words, or a text of no stated kind; not chords, events and addresses.
		if (sylt->type() != ID3v2::SynchronizedLyricsFrame::Lyrics && sylt->type() != ID3v2::SynchronizedLyricsFrame::Other &&
		    sylt->type() != ID3v2::SynchronizedLyricsFrame::TextTranscription)
			continue;
		const bool in_frames = sylt->timestampFormat() == ID3v2::SynchronizedLyricsFrame::AbsoluteMpegFrames;
		if (in_frames && frame_seconds <= 0) continue;
		const ID3v2::SynchronizedLyricsFrame::SynchedTextList pieces = sylt->synchedText();
		bool breaks = false;
		for (const auto& piece : pieces) breaks = breaks || piece.text.find("\n") != -1 || piece.text.find("\r") != -1;
		std::vector<LyricLine> lines;
		bool open = false;                 // a line is being put together
		for (const auto& piece : pieces) {
			const double at = in_frames ? piece.time * frame_seconds : piece.time / 1000.0;
			const std::string words = text(piece.text);
			if (!breaks) {
				lines.push_back({at, trimmed(words)});
				continue;
			}
			// Syllables or words, each with its time: the pieces of their line (a line break ends it).
			for (size_t from = 0;;) {
				const size_t br = words.find_first_of("\r\n", from);
				const std::string part = words.substr(from, br == std::string::npos ? std::string::npos : br - from);
				if (!part.empty()) {
					if (!open) {
						lines.push_back({at, {}});
						open = true;
					}
					lines.back().text += part;
					lines.back().pieces.push_back({part, at, -1});
				}
				if (br == std::string::npos) break;
				open = false;
				from = br + 1;
			}
		}
		for (LyricLine& line : lines) {
			line.text = trimmed(line.text);
			// A line that came in one piece has no times of its own words.
			line.own_times = line.pieces.size() > 1;
			if (!line.own_times) line.pieces.clear();
		}
		if (!lines.empty()) return timed_text(lines);
	}
	return {};
}

void describe(TagLib::File* file, const TagLib::AudioProperties* props, FileAudio& a) {
	if (props) {
		a.seconds = props->lengthInMilliseconds() / 1000.0;
		a.rate = props->sampleRate();
		a.channels = props->channels();
		a.kbps = props->bitrate();
	}
	using namespace TagLib;
	if (auto* f = dynamic_cast<FLAC::File*>(file)) {
		a.format = "FLAC";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (auto* f = dynamic_cast<MPEG::File*>(file)) {
		// The same reader takes the whole family: AAC as a bare stream (".aac"), and the older layers.
		const MPEG::Properties* p = f->audioProperties();
		a.format = p && p->isADTS() ? "AAC" : p && p->layer() == 2 ? "MP2" : p && p->layer() == 1 ? "MP1" : "MP3";
	} else if (dynamic_cast<Ogg::Vorbis::File*>(file)) {
		a.format = "Vorbis";
	} else if (dynamic_cast<Ogg::Opus::File*>(file)) {
		a.format = "Opus";
	} else if (auto* f = dynamic_cast<Ogg::FLAC::File*>(file)) {
		a.format = "FLAC";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (dynamic_cast<Ogg::Speex::File*>(file)) {
		a.format = "Speex";
	} else if (auto* f = dynamic_cast<MP4::File*>(file)) {
		const bool alac = f->audioProperties() && f->audioProperties()->codec() == MP4::Properties::ALAC;
		a.format = alac ? "ALAC" : "AAC";
		a.lossless = alac;
		if (f->audioProperties()) a.bits = alac ? f->audioProperties()->bitsPerSample() : 0;
	} else if (auto* f = dynamic_cast<RIFF::WAV::File*>(file)) {
		a.format = "WAV";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (auto* f = dynamic_cast<RIFF::AIFF::File*>(file)) {
		a.format = "AIFF";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (auto* f = dynamic_cast<APE::File*>(file)) {
		a.format = "Monkey's Audio";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (auto* f = dynamic_cast<WavPack::File*>(file)) {
		a.format = "WavPack";
		a.lossless = f->audioProperties() && f->audioProperties()->isLossless();
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (auto* f = dynamic_cast<TrueAudio::File*>(file)) {
		a.format = "True Audio";
		a.lossless = true;
		if (f->audioProperties()) a.bits = f->audioProperties()->bitsPerSample();
	} else if (dynamic_cast<MPC::File*>(file)) {
		a.format = "Musepack";
	} else if (dynamic_cast<ASF::File*>(file)) {
		a.format = "WMA";
	} else if (dynamic_cast<DSF::File*>(file)) {
		a.format = "DSF";
		a.lossless = true;
		a.bits = 1;
	} else if (dynamic_cast<DSDIFF::File*>(file)) {
		a.format = "DSDIFF";
		a.lossless = true;
		a.bits = 1;
	}
}

}  // namespace

std::vector<std::string> names_in(const std::string& value) {
	std::vector<std::string> out;
	size_t start = 0;
	for (;;) {
		const size_t at = value.find(';', start);
		const std::string one = trimmed(value.substr(start, at == std::string::npos ? std::string::npos : at - start));
		if (!one.empty() && std::find(out.begin(), out.end(), one) == out.end()) out.push_back(one);
		if (at == std::string::npos) break;
		start = at + 1;
	}
	return out;
}

std::string Tags::artist_text() const { return !artist.empty() ? artist : joined(artists); }
std::string Tags::album_artist_text() const { return !album_artist.empty() ? album_artist : joined(album_artists); }

int Tags::year() const {
	for (size_t i = 0; i + 4 <= date.size(); ++i) {
		bool digits = true;
		for (size_t k = 0; k < 4; ++k) digits = digits && std::isdigit((unsigned char)date[i + k]);
		if (digits && (i + 4 == date.size() || !std::isdigit((unsigned char)date[i + 4]))) return std::atoi(date.substr(i, 4).c_str());
	}
	return 0;
}

// A rating written into the file. The fields and scales are those of Kid3's table (its
// tagconfig.cpp: POPM 1/64/128/196/255 as Windows Explorer reads them, Traktor's POPM
// 51/102/153/204/255, WMA's WM/SharedUserRating 1/25/50/75/99, RATING and MP4's "rate" in
// percent) and of Strawberry's tagger (FMPS_Rating as a fraction: ID3's TXXX, Vorbis and APE
// FMPS_RATING, MP4's "----:com.apple.iTunes:FMPS_Rating", WMA's "FMPS/Rating"); both read on
// 2026-12-07. The first that rates is taken, POPM first.
static int rating_in(TagLib::File* file, const TagLib::PropertyMap& map) {
	using namespace TagLib;
	if (ID3v2::Tag* tag = id3_of(file))
		for (const ID3v2::Frame* frame : tag->frameList("POPM"))
			if (const auto* popm = dynamic_cast<const ID3v2::PopularimeterFrame*>(frame); popm && popm->rating() > 0)
				return rating_from_popm(popm->rating(), text(popm->email()));
	const auto in = [&](const char* key, bool fraction) {
		const auto it = map.find(key);
		if (it == map.end() || it->second.isEmpty()) return 0;
		return fraction ? rating_from_fraction(text(it->second.front())) : rating_from_text(text(it->second.front()));
	};
	// FMPS ratings, and Quod Libet's RATING:<who>, are fractions whatever they look like:
	// Strawberry writes five stars as "1".
	if (const int r = in("FMPS_RATING", true)) return r;
	if (const int r = in("RATING", false)) return r;
	for (const auto& [key, values] : map)
		if (text(key).rfind("RATING:", 0) == 0 && !values.isEmpty())
			if (const int r = rating_from_fraction(text(values.front()))) return r;
	if (auto* mp4 = dynamic_cast<MP4::File*>(file); mp4 && mp4->tag()) {
		const MP4::Tag* tag = mp4->tag();
		if (tag->contains("----:com.apple.iTunes:FMPS_Rating")) {
			const StringList v = tag->item("----:com.apple.iTunes:FMPS_Rating").toStringList();
			if (!v.isEmpty())
				if (const int r = rating_from_fraction(text(v.front()))) return r;
		}
		if (tag->contains("rate")) {
			const MP4::Item item = tag->item("rate");
			const StringList v = item.toStringList();
			// Written as text by most, as a number by some. Looked at before it is made an int: a
			// number no int holds ("1e30", "nan") made into one is undefined.
			const double given = !v.isEmpty() ? parse_number(text(v.front())) : item.toInt();
			const int percent = given > -1 && given < 101 ? (int)given : 0;
			if (percent > 0 && percent <= 100) return std::clamp((percent + 5) / 10, 1, 10);
		}
	}
	if (auto* asf = dynamic_cast<ASF::File*>(file); asf && asf->tag()) {
		const ASF::AttributeListMap& attributes = asf->tag()->attributeListMap();
		int shared = 0;
		if (const auto it = attributes.find("WM/SharedUserRating"); it != attributes.end() && !it->second.isEmpty()) {
			const unsigned v = it->second.front().toUInt();
			// Kid3's thresholds: half way between two stars' values.
			if (v > 0) shared = v < 13 ? 2 : v < 38 ? 4 : v < 63 ? 6 : v < 87 ? 8 : 10;
		}
		if (const auto it = attributes.find("FMPS/Rating"); it != attributes.end() && !it->second.isEmpty()) {
			const std::string said = text(it->second.front().toString());
			// Two figures behind the point: Arietta wrote both. Where they do not fit any more, somebody gave
			// another rating since where Windows keeps one, which leaves the fraction as it is.
			const bool ours = said.size() == 4 && said[1] == '.' && said[3] == '0';
			if (const int r = rating_from_fraction(said); r > 0 && !(ours && shared > 0 && shared != (r + 1) / 2 * 2)) return r;
		}
		if (shared > 0) return shared;
	}
	return 0;
}

int rating_from_popm(int v, std::string_view email) {
	if (email == "traktor@native-instruments.de") {
		// Its own values, 51 a star: the thresholds half way between them.
		if (v <= 0) return 0;
		return v < 77 ? 2 : v < 128 ? 4 : v < 179 ? 6 : v < 230 ? 8 : 10;
	}
	switch (v) {
	// MusicBee's halves, which fall among the whole stars of the ranges below.
	case 13: return 1;
	case 54: return 3;
	case 118: return 5;
	case 186: return 7;
	case 242: return 9;
	default: break;
	}
	if (v <= 0) return 0;
	return v < 32 ? 2 : v < 96 ? 4 : v < 160 ? 6 : v < 224 ? 8 : 10;
}

int popm_from_rating(int rating) {
	static const int values[] = {0, 13, 1, 54, 64, 118, 128, 186, 196, 242, 255};
	return values[std::clamp(rating, 0, 10)];
}

int rating_from_fraction(const std::string& written) {
	std::string s = trimmed(written);
	std::replace(s.begin(), s.end(), ',', '.');
	size_t used = 0;
	const double v = parse_number(s, 0, &used);
	if (used == 0 || !(v > 0) || v > 1) return 0;
	return std::clamp((int)std::lround(v * 10), 1, 10);
}

int rating_from_text(const std::string& written) {
	std::string s = trimmed(written);
	std::replace(s.begin(), s.end(), ',', '.');
	size_t used = 0;
	const double v = parse_number(s, 0, &used);
	if (used == 0 || !(v > 0) || v > 255) return 0;
	const bool fraction = s.find('.') != std::string::npos && v <= 1.0;
	if (fraction) return std::clamp((int)std::lround(v * 10), 0, 10);
	if (v <= 5) return std::clamp((int)std::lround(v * 2), 1, 10);
	if (v <= 10) return (int)std::lround(v);
	if (v <= 100) return std::clamp((int)std::lround(v / 10), 1, 10);
	return rating_from_popm((int)std::lround(v));
}

bool read_tags(const std::string& path, Tags& t, FileAudio* audio, std::vector<Picture>* pictures, std::string* error, bool* has_picture) {
	// Opened to be read and nothing else (given a name, TagLib asks to write first).
	TagLib::FileStream stream(path.c_str(), true);
	return read_tags(stream, t, audio, pictures, error, has_picture);
}

bool read_tags(TagLib::IOStream& stream, Tags& t, FileAudio* audio, std::vector<Picture>* pictures, std::string* error, bool* has_picture) {
	t = Tags{};
	if (!stream.isOpen()) {
		if (error) *error = "the file cannot be opened";
		return false;
	}
	stream.seek(0);                    // (some of TagLib's readers begin where the stream stands)
	TagLib::FileRef ref(&stream, true, TagLib::AudioProperties::Average);
	if (ref.isNull() || !ref.file() || !ref.file()->isValid()) {
		if (error) *error = "not a kind of file whose tags can be read, or damaged";
		return false;
	}
	const TagLib::PropertyMap map = ref.file()->properties();

	t.title = first_of(map, "TITLE");
	t.title_sort = first_of(map, "TITLESORT");
	t.subtitle = first_of(map, "SUBTITLE");
	// A tagger that knows the artists one by one writes them as ARTISTS and the line to show as ARTIST.
	t.artists = list_of(map, "ARTISTS");
	const std::vector<std::string> shown = list_of(map, "ARTIST");
	if (t.artists.empty()) t.artists = shown;
	const auto artist_values = map.find("ARTIST");
	if (artist_values != map.end() && artist_values->second.size() == 1) t.artist = trimmed(text(artist_values->second.front()));
	if (t.artist.find(';') != std::string::npos) t.artist.clear();          // a list written in one value is no display line
	t.artist_sort = first_of(map, "ARTISTSORT");
	t.album = first_of(map, "ALBUM");
	t.album_sort = first_of(map, "ALBUMSORT");
	t.album_artists = list_of(map, "ALBUMARTIST");
	if (t.album_artists.empty()) t.album_artists = list_of(map, "ALBUM ARTIST");
	const auto album_artist_values = map.find("ALBUMARTIST");
	if (album_artist_values != map.end() && album_artist_values->second.size() == 1) t.album_artist = trimmed(text(album_artist_values->second.front()));
	if (t.album_artist.find(';') != std::string::npos) t.album_artist.clear();
	t.album_artist_sort = first_of(map, "ALBUMARTISTSORT");
	// Writers of a song are commonly given as "Lennon/McCartney", genres as "Rock, Pop". (Not so the
	// artist: AC/DC is one. And not composers at commas: "Bach, Johann Sebastian" is one too.)
	t.composers = writers_apart(list_of(map, "COMPOSER", "/"));
	t.lyricists = writers_apart(list_of(map, "LYRICIST", "/"));
	t.conductors = list_of(map, "CONDUCTOR");
	{
		// One genre has commas in its name, in a catalogue many taggers take their genres from.
		const std::string whole = line_of(map, "GENRE");
		std::string low = whole;
		for (char& c : low) c = (char)std::tolower((unsigned char)c);
		if (low == "folk, world, & country") t.genres = {whole};
		else t.genres = list_of(map, "GENRE", ",");
	}
	t.work = first_of(map, "WORK");
	t.movement = first_of(map, "MOVEMENTNAME");
	int unused = 0;
	number_of(first_of(map, "MOVEMENTNUMBER"), t.movement_number, t.movement_total);
	// "MOVEMENT" is the movement's number where the name has a tag of its own (the custom in FLAC
	// and Ogg files), and its name in files of programs that know only this one tag.
	const std::string movement = first_of(map, "MOVEMENT");
	if (!movement.empty() && std::isdigit((unsigned char)movement[0])) number_of(movement, t.movement_number, t.movement_total);
	else if (t.movement.empty()) t.movement = movement;
	number_of(first_of(map, "MOVEMENTCOUNT"), t.movement_total, unused);
	number_of(first_of(map, "MOVEMENTTOTAL"), t.movement_total, unused);
	t.date = first_of(map, "DATE");
	t.original_date = first_of(map, "ORIGINALDATE");
	if (t.original_date.empty()) t.original_date = first_of(map, "ORIGINALYEAR");
	number_of(first_of(map, "TRACKNUMBER"), t.track, t.track_total);
	number_of(first_of(map, "TRACKTOTAL"), t.track_total, unused);
	number_of(first_of(map, "TOTALTRACKS"), t.track_total, unused);
	number_of(first_of(map, "DISCNUMBER"), t.disc, t.disc_total);
	number_of(first_of(map, "DISCTOTAL"), t.disc_total, unused);
	number_of(first_of(map, "TOTALDISCS"), t.disc_total, unused);
	t.disc_subtitle = first_of(map, "DISCSUBTITLE");
	const std::string compilation = first_of(map, "COMPILATION");
	t.compilation = !compilation.empty() && compilation != "0";
	t.label = first_of(map, "LABEL");
	if (t.label.empty()) t.label = first_of(map, "ORGANIZATION");
	t.catalog_number = first_of(map, "CATALOGNUMBER");
	t.comment = line_of(map, "COMMENT");
	{
		// The words of the song: every kind of tag has a field for them, taggers have their own
		// names besides, and ID3 has a frame for words with times. All are text, with times in
		// it or without (lyrics.h); the first that has times is taken, else the first there is.
		std::vector<std::string> found = {timed_lyrics_of(ref.file()), first_of(map, "SYNCEDLYRICS"), first_of(map, "LYRICS"), first_of(map, "UNSYNCEDLYRICS"),
		                                  first_of(map, "UNSYNCED LYRICS")};
		// ID3's frame for plain words may have a description, and then comes under a name with that behind it.
		for (const auto& [key, values] : map)
			if (text(key).rfind("LYRICS:", 0) == 0 && !values.isEmpty()) found.push_back(trimmed(text(values.front())));
		// (More than a megabyte is not the words of a song, as for a file beside the music.)
		std::erase_if(found, [](const std::string& words) { return words.size() > (1u << 20); });
		for (const std::string& words : found)
			if (t.lyrics.empty() && !words.empty() && parse_lyrics(words).timed) t.lyrics = words;
		for (const std::string& words : found)
			if (t.lyrics.empty()) t.lyrics = words;
	}
	t.mb_recording_id = first_of(map, "MUSICBRAINZ_TRACKID");            // the tag's name is older than the thing it holds
	t.mb_track_id = first_of(map, "MUSICBRAINZ_RELEASETRACKID");
	t.mb_album_id = first_of(map, "MUSICBRAINZ_ALBUMID");
	t.mb_release_group_id = first_of(map, "MUSICBRAINZ_RELEASEGROUPID");
	t.isrc = first_of(map, "ISRC");
	t.rating = rating_in(ref.file(), map);
	t.track_gain = gain_of(map, "REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK");
	t.album_gain = gain_of(map, "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK");
	// Opus files say it in 1/256 dB against -23 LUFS, 5 dB below ReplayGain's reference (RFC 7845).
	for (auto [key, gain] : {std::pair{"R128_TRACK_GAIN", &t.track_gain}, std::pair{"R128_ALBUM_GAIN", &t.album_gain}}) {
		const std::string q = first_of(map, key);
		size_t used = 0;
		const double v = q.empty() ? 0 : parse_number(q, 0, &used);
		if (!gain->known && used > 0 && used == q.size() && believable_gain(v / 256.0 + 5.0)) {
			gain->known = true;
			gain->db = v / 256.0 + 5.0;
		}
	}

	// Where the list of properties says nothing, the format's plain tag may: DSDIFF's own texts, tags
	// of formats that know a handful of fields only.
	if (const TagLib::Tag* plain = ref.tag()) {
		if (t.title.empty()) t.title = trimmed(text(plain->title()));
		if (t.album.empty()) t.album = trimmed(text(plain->album()));
		if (t.artists.empty() && !plain->artist().isEmpty()) t.artists.push_back(trimmed(text(plain->artist())));
		if (t.genres.empty() && !plain->genre().isEmpty()) t.genres.push_back(trimmed(text(plain->genre())));
		if (t.date.empty() && plain->year() > 0) t.date = std::to_string(plain->year());
		if (t.track == 0 && plain->track() > 0) t.track = (int)plain->track();
	}

	for (const auto& [key, values] : map) {
		const std::string name = text(key);
		// "PERFORMER:VIOLIN" = name: who plays the violin
		if (name.rfind("PERFORMER", 0) == 0) {
			std::string role = name.size() > 10 ? name.substr(10) : std::string();
			std::transform(role.begin(), role.end(), role.begin(), [](unsigned char c) { return (char)std::tolower(c); });
			for (const TagLib::String& value : values) {
				std::string who = trimmed(text(value)), part = role;
				// Without a part in the tag's name, it is often written behind the name in brackets.
				const size_t open = who.rfind(" (");
				if (part.empty() && open != std::string::npos && open > 0 && who.back() == ')') {
					part = who.substr(open + 2, who.size() - open - 3);
					who = trimmed(who.substr(0, open));
				}
				if (!who.empty()) t.performers.emplace_back(who, part);
			}
			continue;
		}
		bool own = name.rfind("LYRICS:", 0) == 0 || name.rfind("RATING:", 0) == 0;
		for (const char* k : kOwn) own = own || name == k;
		if (own) continue;
		for (const TagLib::String& value : values) {
			const std::string v = trimmed(text(value));
			if (!v.empty()) t.other.emplace_back(name, v);
		}
	}

	// What ripping programs write when they know nothing is nothing.
	const auto is_placeholder = [](const std::string& value, std::initializer_list<const char*> words) {
		std::string low;
		for (const char c : value)
			if (c != '[' && c != ']' && c != '<' && c != '>') low.push_back((char)std::tolower((unsigned char)c));
		for (const char* w : words)
			if (low == w) return true;
		return false;
	};
	const auto without_placeholders = [&](std::vector<std::string>& names, std::initializer_list<const char*> words) {
		names.erase(std::remove_if(names.begin(), names.end(), [&](const std::string& n) { return is_placeholder(n, words); }), names.end());
	};
	without_placeholders(t.artists, {"unknown artist", "unknown"});
	without_placeholders(t.album_artists, {"unknown artist", "unknown"});
	without_placeholders(t.composers, {"unknown composer", "unknown"});
	without_placeholders(t.genres, {"unknown genre", "unknown"});
	if (is_placeholder(t.artist, {"unknown artist", "unknown"})) t.artist.clear();
	if (is_placeholder(t.album_artist, {"unknown artist", "unknown"})) t.album_artist.clear();
	if (is_placeholder(t.album, {"unknown album", "unknown"})) t.album.clear();
	if (is_placeholder(t.title, {"unknown track", "unknown title"})) t.title.clear();

	if (audio) {
		*audio = FileAudio{};
		describe(ref.file(), ref.audioProperties(), *audio);
	}
	if (has_picture) *has_picture = ref.file()->complexPropertyKeys().contains("PICTURE");
	if (pictures) {
		pictures->clear();
		for (const TagLib::VariantMap& p : ref.file()->complexProperties("PICTURE")) {
			Picture pic;
			const auto get = [&](const char* key) {
				const auto it = p.find(key);
				return it == p.end() ? TagLib::Variant() : it->second;
			};
			const TagLib::ByteVector data = get("data").toByteVector();
			if (data.isEmpty()) continue;
			pic.data.assign(data.begin(), data.end());
			pic.mime = text(get("mimeType").toString());
			pic.kind = text(get("pictureType").toString());
			pic.description = text(get("description").toString());
			pictures->push_back(std::move(pic));
		}
	}
	return true;
}

}  // namespace arietta
