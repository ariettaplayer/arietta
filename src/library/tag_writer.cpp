// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/tag_writer.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <system_error>

#include <aifffile.h>
#include <apefile.h>
#include <asffile.h>
#include <asftag.h>
#include <apetag.h>
#include <dsdifffile.h>
#include <dsffile.h>
#include <fileref.h>
#include <flacfile.h>
#include <id3v1genres.h>
#include <id3v1tag.h>
#include <id3v2header.h>
#include <id3v2tag.h>
#include <infotag.h>
#include <mp4file.h>
#include <mp4itemfactory.h>
#include <mp4tag.h>
#include <mpcfile.h>
#include <oggfile.h>
#include <opusfile.h>
#include <mpegfile.h>
#include <popularimeterframe.h>
#include <textidentificationframe.h>
#include <tfilestream.h>
#include <tpropertymap.h>
#include <trueaudiofile.h>
#include <tvariant.h>
#include <wavfile.h>
#include <wavpackfile.h>
#include <xiphcomment.h>

#include "engine/numbers.h"
#include "engine/source.h"
#include "engine/text_in.h"
#include "library/checked_stream.h"
#include "library/flac_tags.h"
#include "library/tag_texts.h"
#include "library/tags.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

constexpr const char* kTraktor = "traktor@native-instruments.de";    // whose POPM frame it is; whole stars only
constexpr double kR128Below = 5.0;           // -23 LUFS is 5 dB below ReplayGain's -18

std::string text(const TagLib::String& s) { return s.to8Bit(true); }
TagLib::String wide(const std::string& s) { return TagLib::String(s, TagLib::String::UTF8); }

std::string trimmed(std::string s) {
	while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
	size_t lead = 0;
	while (lead < s.size() && std::isspace((unsigned char)s[lead])) ++lead;
	return s.substr(lead);
}

std::string lower_ending(std::string_view path) {
	const size_t slash = path.find_last_of('/');
	const size_t dot = path.find_last_of('.');
	if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) return {};
	std::string e(path.substr(dot));
	for (char& c : e) c = (char)std::tolower((unsigned char)c);
	return e;
}

// A name that can be written, the tag that holds it (as TagLib names tags of every kind), and
// the tags that belonged to the old name and would go on speaking for it.
struct Field {
	const char* name;
	const char* key;
	std::vector<const char*> stale;
	enum Kind { Text, Names, Number, Rating, Gain, Peak } kind;
};

const std::vector<Field>& fields() {
	static const std::vector<Field> all = {
		{"title", "TITLE", {"TITLESORT"}, Field::Text},
		{"artist", "ARTIST", {"ARTISTS", "ARTISTSORT"}, Field::Names},
		{"album", "ALBUM", {"ALBUMSORT"}, Field::Text},
		{"albumartist", "ALBUMARTIST", {"ALBUM ARTIST", "ALBUMARTISTSORT"}, Field::Names},
		{"composer", "COMPOSER", {"COMPOSERSORT"}, Field::Names},
		{"genre", "GENRE", {}, Field::Names},
		{"date", "DATE", {}, Field::Text},
		{"track", "TRACKNUMBER", {}, Field::Number},
		{"disc", "DISCNUMBER", {}, Field::Number},
		// 0 to 10 as the library counts; see rating_fields() for where it goes.
		{"rating", "FMPS_RATING", {}, Field::Rating},
		// How loud, as ReplayGain says it: gains in dB against -18 LUFS, peaks as a fraction of
		// full scale (the values as plain numbers; written in the form other programs write).
		{"track_gain", "REPLAYGAIN_TRACK_GAIN", {}, Field::Gain},
		{"track_peak", "REPLAYGAIN_TRACK_PEAK", {}, Field::Peak},
		{"album_gain", "REPLAYGAIN_ALBUM_GAIN", {}, Field::Gain},
		{"album_peak", "REPLAYGAIN_ALBUM_PEAK", {}, Field::Peak},
	};
	return all;
}

const Field* field_called(const std::string& name) {
	for (const Field& f : fields())
		if (name == f.name) return &f;
	return nullptr;
}

TagLib::ID3v2::Tag* id3_of(TagLib::File* file);

int number_in(const std::string& value) { return std::max(0, std::atoi(value.c_str())); }

// What kind of file it is, as far as loudness goes: Opus keeps its gains as R128_TRACK_GAIN
// and R128_ALBUM_GAIN (in 1/256 dB against -23 LUFS; RFC 7845 says REPLAYGAIN_* must not be
// used there) and no peaks; DSD is made into PCM by other players at levels of their own.
struct FileKind {
	bool opus = false, dsd = false;
};

FileKind kind_of(TagLib::File* file) {
	FileKind k;
	k.opus = dynamic_cast<TagLib::Ogg::Opus::File*>(file) != nullptr;
	k.dsd = dynamic_cast<TagLib::DSF::File*>(file) != nullptr || dynamic_cast<TagLib::DSDIFF::File*>(file) != nullptr;
	return k;
}

FileKind kind_of(const std::string& path) {
	TagLib::FileRef ref(path.c_str(), false);
	return ref.isNull() ? FileKind{} : kind_of(ref.file());
}

// Whether the tags, as the library reads them, say this already.
bool says(const Tags& t, const Field& f, const std::string& value, const FileKind& kind = {}) {
	const std::string name = f.name;
	if (f.kind == Field::Gain || f.kind == Field::Peak) {
		const Tags::Gain& g = name.rfind("track", 0) == 0 ? t.track_gain : t.album_gain;
		const double v = parse_number(value);
		if (f.kind == Field::Gain) return g.known && std::fabs(g.db - v) < (kind.opus ? 0.0025 : 0.005);
		return kind.opus || std::fabs(g.peak - v) < 0.0000006;     // (Opus files keep no peak)
	}
	if (name == "title") return t.title == value;
	if (name == "artist") return t.artists == names_in(value);
	if (name == "album") return t.album == value;
	if (name == "albumartist") return t.album_artists == names_in(value);
	if (name == "composer") return t.composers == names_in(value);
	if (name == "genre") return t.genres == names_in(value);
	if (name == "date") return t.date == value;
	if (name == "track") return t.track == number_in(value);
	if (name == "disc") return t.disc == number_in(value);
	if (name == "rating") return t.rating == std::min(number_in(value), 10);
	return false;
}

// Whether the file says this rating as well as it can, though it reads back as the next whole star:
// a half in Traktor's POPM, which keeps whole ones only, with every other rating in the tag at the half.
bool says_the_star_above(TagLib::File* file, int rating) {
	const TagLib::ID3v2::Tag* tag = rating % 2 == 1 ? id3_of(file) : nullptr;
	bool traktor = false;
	if (tag)
		for (const TagLib::ID3v2::Frame* frame : tag->frameList("POPM"))
			if (const auto* popm = dynamic_cast<const TagLib::ID3v2::PopularimeterFrame*>(frame)) {
				const bool his = text(popm->email()) == kTraktor;
				if (rating_from_popm(popm->rating(), text(popm->email())) != (his ? rating + 1 : rating)) return false;
				traktor = traktor || his;
			}
	if (!traktor) return false;
	for (const auto& [key, values] : file->properties()) {
		const std::string name = text(key), said = values.isEmpty() ? std::string() : text(values.front());
		if (name == "RATING" ? rating_from_text(said) != rating : (name == "FMPS_RATING" || name.starts_with("RATING:")) && rating_from_fraction(said) != rating) return false;
	}
	return true;
}
bool says_the_star_above(TagLib::IOStream& stream, const Field& f, const std::string& value) {
	if (f.kind != Field::Rating) return false;
	stream.seek(0);
	TagLib::FileRef ref(&stream, false);
	return !ref.isNull() && says_the_star_above(ref.file(), std::min(number_in(value), 10));
}
bool says_the_star_above(const std::string& path, const Field& f, const std::string& value) {
	if (f.kind != Field::Rating) return false;
	TagLib::FileStream stream(path.c_str(), true);
	return stream.isOpen() && says_the_star_above(stream, f, value);
}

// The tags as the reader gets them, without what is empty.
using Props = std::map<std::string, std::vector<std::string>>;

Props props_of(const TagLib::PropertyMap& map) {
	Props out;
	for (const auto& [key, values] : map) {
		std::vector<std::string> kept;
		for (const TagLib::String& value : values)
			if (!value.isEmpty()) kept.push_back(text(value));
		if (!kept.empty()) out[text(key)] = std::move(kept);
	}
	return out;
}

// The ID3v2 tag of a file whose main tag that is, if the file on the disk has one.
TagLib::ID3v2::Tag* id3_of(TagLib::File* file) {
	using namespace TagLib;
	if (auto* f = dynamic_cast<MPEG::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<RIFF::WAV::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<RIFF::AIFF::File*>(file)) return f->hasID3v2Tag() ? f->tag() : nullptr;
	if (auto* f = dynamic_cast<DSF::File*>(file)) return f->tag() && !f->tag()->frameList().isEmpty() ? f->tag() : nullptr;
	if (auto* f = dynamic_cast<DSDIFF::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	if (auto* f = dynamic_cast<TrueAudio::File*>(file)) return f->hasID3v2Tag() ? f->ID3v2Tag() : nullptr;
	return nullptr;
}

std::string upper(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

// A frame of an ID3v2 tag by its name: its four letters, and for a text of the tagger's own
// ("TXXX") the name the tagger gave it as well.
std::string frame_name(const TagLib::ID3v2::Frame* frame) {
	const TagLib::ByteVector id = frame->frameID();
	std::string name(id.data(), id.size());
	if (const auto* own = dynamic_cast<const TagLib::ID3v2::UserTextIdentificationFrame*>(frame)) name += ":" + upper(text(own->description()));
	return name;
}

// What is compared between the file and its copy apart from the audio itself.
struct Look {
	Props props;
	std::vector<std::string> beyond;                                          // what the file carries that is no plain tag, by TagLib's names for it
	std::map<std::string, TagLib::List<TagLib::VariantMap>> things;          // pictures and the like, whole
	// An ID3v2 tag frame by frame, without the frames that are being written: the list of tags
	// above is what TagLib makes of the frames, and two frames can come to the same there.
	bool has_frames = false;
	std::vector<std::string> frames;
	// An MP4 tag atom by atom, the same way: TagLib's list of names takes a freeform atom's name
	// in capitals ("iTunNORM" is "ITUNNORM"), so two atoms can come to one name there too.
	bool has_atoms = false;
	std::vector<std::string> atoms;
	int rate = 0, channels = 0, ms = 0;
};

std::string lower_text(std::string s) {
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

// Where a file of these kinds keeps a rating outside its list of names (MP4's "rate", WMA's
// attributes), and the freeform atoms of MP4 that hold one: left out of the comparison while a
// rating is being written, like POPM's rating.
bool holds_a_rating(const std::string& name) {
	const std::string n = lower_text(name);
	return n == "rate" || n == "----:com.apple.itunes:fmps_rating" || n == "----:com.apple.itunes:rating" || n == "fmps/rating" || n == "wm/shareduserrating";
}

// An MP4 atom's value as text that is equal where the value is.
std::string rendered(const TagLib::MP4::Item& item) {
	using Type = TagLib::MP4::Item::Type;
	const auto bytes = [](const TagLib::ByteVector& b) { return std::string(b.data(), b.size()); };
	std::string out = std::to_string((int)item.atomDataType()) + ":";
	switch (item.type()) {
	case Type::Bool: return out + "b" + std::to_string(item.toBool());
	case Type::Int: return out + "i" + std::to_string(item.toInt());
	case Type::IntPair: return out + "p" + std::to_string(item.toIntPair().first) + "/" + std::to_string(item.toIntPair().second);
	case Type::Byte: return out + "y" + std::to_string(item.toByte());
	case Type::UInt: return out + "u" + std::to_string(item.toUInt());
	case Type::LongLong: return out + "l" + std::to_string(item.toLongLong());
	case Type::StringList:
		out += "s";
		for (const TagLib::String& s : item.toStringList()) out += text(s) + '\x01';
		return out;
	case Type::ByteVectorList:
		out += "v";
		for (const TagLib::ByteVector& b : item.toByteVectorList()) out += bytes(b) + '\x01';
		return out;
	case Type::CoverArtList:
		out += "c";
		for (const TagLib::MP4::CoverArt& art : item.toCoverArtList()) out += std::to_string((int)art.format()) + bytes(art.data()) + '\x01';
		return out;
	default: return out + "?";
	}
}

// An MP4 atom's name as TagLib keeps it: Latin-1 bytes ("\xA9nam" for the title).
std::string atom_bytes(const TagLib::String& name) { return name.to8Bit(false); }
std::string atom_bytes(const TagLib::ByteVector& name) { return std::string(name.data(), name.size()); }

// The atoms an edit of an MP4 tag is about, by their names in small letters.
std::vector<std::string> atoms_of(const std::vector<std::pair<std::string, std::vector<std::string>>>& edits) {
	std::vector<std::string> names;
	for (const auto& [key, values] : edits) {
		const TagLib::ByteVector name = TagLib::MP4::ItemFactory::instance()->nameForPropertyKey(TagLib::String(key, TagLib::String::UTF8));
		if (!name.isEmpty()) names.push_back(lower_text(atom_bytes(name)));
	}
	return names;
}

// A POPM frame without its rating: whose it is and how often it counts the song played.
std::string popm_kept(const TagLib::ID3v2::Frame* frame) {
	const auto* popm = dynamic_cast<const TagLib::ID3v2::PopularimeterFrame*>(frame);
	return popm ? "POPM=" + text(popm->email()) + "\x01" + std::to_string(popm->counter()) : std::string("POPM=?");
}

// `rating`: the rating is being written, so of a POPM frame only owner and counter must stay.
Look look_at(TagLib::File* file, const TagLib::AudioProperties* audio, const std::vector<std::string>& my_frames, bool rating = false,
             const std::vector<std::string>& my_atoms = {}) {
	Look l;
	const TagLib::PropertyMap map = file->properties();
	l.props = props_of(map);
	for (const TagLib::String& s : map.unsupportedData())
		if (!rating || !holds_a_rating(text(s))) l.beyond.push_back(text(s));
	std::sort(l.beyond.begin(), l.beyond.end());
	for (const TagLib::String& key : file->complexPropertyKeys()) l.things[text(key)] = file->complexProperties(key);
	if (const TagLib::ID3v2::Tag* tag = id3_of(file)) {
		l.has_frames = true;
		for (const TagLib::ID3v2::Frame* frame : tag->frameList()) {
			const std::string name = frame_name(frame);
			if (std::find(my_frames.begin(), my_frames.end(), name) != my_frames.end()) continue;
			if (rating && name == "POPM") {
				l.frames.push_back(popm_kept(frame));
				continue;
			}
			// Words by what they say (the same words may be written in another set of letters when
			// a tag is written again); pictures and files are compared above; the rest byte for byte.
			const bool words = name[0] == 'T' || name[0] == 'W' || name == "COMM" || name == "USLT" || name == "IPLS" || name == "APIC" || name == "GEOB";
			const TagLib::ByteVector bytes = words ? TagLib::ByteVector() : frame->render();
			l.frames.push_back(name + "=" + (words ? text(frame->toString()) : std::string(bytes.data(), bytes.size())));
		}
		std::sort(l.frames.begin(), l.frames.end());
	}
	if (const auto* mp4 = dynamic_cast<TagLib::MP4::File*>(file); mp4 && mp4->tag()) {
		l.has_atoms = true;
		for (const auto& [name, item] : mp4->tag()->itemMap()) {
			const std::string n = atom_bytes(name);
			if (std::find(my_atoms.begin(), my_atoms.end(), lower_text(n)) != my_atoms.end()) continue;
			if (rating && holds_a_rating(n)) continue;
			l.atoms.push_back(n + "=" + rendered(item));
		}
		std::sort(l.atoms.begin(), l.atoms.end());
	}
	if (audio) {
		l.rate = audio->sampleRate();
		l.channels = audio->channels();
		l.ms = audio->lengthInMilliseconds();
	}
	return l;
}

// How this file's tags are written.
struct Custom {
	bool many = false;                                        // several values are written one by one
	TagLib::ID3v2::Version version = TagLib::ID3v2::v3;       // of its ID3v2 tag, where it has or gets one
	std::string problem;
};

Custom custom_of(TagLib::File* file) {
	using namespace TagLib;
	Custom c;
	const ID3v2::Tag* id3 = id3_of(file);
	if (dynamic_cast<TrueAudio::File*>(file)) {
		// TagLib writes this kind of file's tag as ID3v2.4 only.
		if (id3 && id3->header()->majorVersion() < 4) c.problem = "its tag is of a version (ID3v2." + std::to_string(id3->header()->majorVersion()) + ") that cannot be kept for this kind of file";
		c.version = ID3v2::v4;
		c.many = true;
		return c;
	}
	const bool id3_kind = dynamic_cast<MPEG::File*>(file) || dynamic_cast<RIFF::WAV::File*>(file) || dynamic_cast<RIFF::AIFF::File*>(file) || dynamic_cast<DSF::File*>(file) ||
	                      dynamic_cast<DSDIFF::File*>(file);
	if (id3_kind) {
		if (id3 && id3->header()->majorVersion() >= 4) {
			c.version = ID3v2::v4;
			c.many = true;
		}
		return c;
	}
	// Vorbis comments and APE tags hold a value as often as one likes.
	c.many = dynamic_cast<FLAC::File*>(file) || dynamic_cast<Ogg::File*>(file) || dynamic_cast<APE::File*>(file) || dynamic_cast<WavPack::File*>(file) ||
	         dynamic_cast<MPC::File*>(file);
	return c;
}

// A tag that is to be another: its name as TagLib names tags of every kind, and its values
// (none: the tag goes).
using Edits = std::vector<std::pair<std::string, std::vector<std::string>>>;

std::string joined(const std::vector<std::string>& names) {
	std::string out;
	for (const std::string& n : names) out += (out.empty() ? "" : "; ") + n;
	return out;
}

TagLib::StringList list_of(const std::vector<std::string>& values) {
	TagLib::StringList list;
	for (const std::string& value : values) list.append(wide(value));
	return list;
}

void edit_map(TagLib::PropertyMap& map, const Edits& edits, bool one_value) {
	for (const auto& [key, values] : edits) {
		const TagLib::String name(key);
		if (values.empty()) map.erase(name);
		else if (one_value && values.size() > 1) map.replace(name, TagLib::StringList(wide(joined(values))));
		else map.replace(name, list_of(values));
	}
}

// The frames an edit of an ID3v2 tag takes out (and, but for the last kind, puts in anew).
std::vector<std::string> frames_of(const Edits& edits) {
	std::vector<std::string> names;
	for (const auto& [key, values] : edits) {
		const TagLib::ByteVector id = TagLib::ID3v2::Frame::keyToFrameID(TagLib::String(key));
		if (id.isEmpty()) {
			names.push_back("TXXX:" + key);
			continue;
		}
		names.emplace_back(id.data(), id.size());
		// The older tag's frames for the date, which some programs write into the newer tag too.
		if (key == "DATE") names.insert(names.end(), {"TYER", "TDAT", "TIME"});
	}
	return names;
}

// An ID3v2 tag that is there: the frames of these tags are taken out and put in anew, and no
// other frame is touched. (TagLib's own way, to hand it the whole list of tags as it should
// be, makes frames anew that only look the same in that list: a real file had the
// year and the day in two frames of the older kind, which came back as one of the newer.)
void edit_frames(TagLib::ID3v2::Tag* tag, const Edits& edits, TagLib::ID3v2::Version version) {
	using namespace TagLib;
	for (const auto& [key, values] : edits) {
		const ByteVector id = ID3v2::Frame::keyToFrameID(String(key));
		if (id.isEmpty()) {
			// A text of the tagger's own by this name: taken out, or (a rating that is there,
			// FMPS_Rating) given the new value under the name it had, written as it was.
			std::vector<ID3v2::Frame*> mine;
			for (ID3v2::Frame* frame : tag->frameList("TXXX"))
				if (frame_name(frame) == "TXXX:" + key) mine.push_back(frame);
			size_t from = 0;
			if (!values.empty() && !mine.empty())
				if (auto* own = dynamic_cast<ID3v2::UserTextIdentificationFrame*>(mine[0])) {
					own->setText(list_of(values));
					from = 1;
				}
			for (size_t i = from; i < mine.size(); ++i) tag->removeFrame(mine[i]);
			if (!values.empty() && from == 0) {
				auto* frame = new ID3v2::UserTextIdentificationFrame(version == ID3v2::v4 ? String::UTF8 : String::Latin1);
				frame->setDescription(String(key));
				frame->setText(list_of(values));
				tag->addFrame(frame);
			}
			continue;
		}
		tag->removeFrames(id);
		if (key == "DATE")
			for (const char* older : {"TYER", "TDAT", "TIME"}) tag->removeFrames(older);
		if (values.empty()) continue;
		auto* frame = new ID3v2::TextIdentificationFrame(id, version == ID3v2::v4 ? String::UTF8 : String::Latin1);
		frame->setText(list_of(values));
		tag->addFrame(frame);
	}
}

// The file's ID3v2 tag gets the names: frame by frame if it is the tag the names are read
// from now; made from all that is read now, with the names changed, if they are read from
// another, older tag so far (or from none).
void edit_id3(TagLib::File* file, TagLib::ID3v2::Tag* tag, const TagLib::PropertyMap& wanted, const Edits& edits, const Custom& custom, TagLib::PropertyMap& rest) {
	if (id3_of(file) == tag && props_of(tag->properties()) == props_of(file->properties())) edit_frames(tag, edits, custom.version);
	else rest = tag->setProperties(wanted);
}

// An older tag the file carries beside its main one: the same names in it, as far as it has
// room for them, and everything else of its own as it is.
void edit_other(TagLib::Tag* tag, const Edits& edits) {
	TagLib::PropertyMap own = tag->properties();
	Edits fitting = edits;
	// ID3v1 has room for a track's number and four figures of a year, and takes nothing it cannot read as
	// such ("3/12", "1973-05-01"): it lost both.
	if (dynamic_cast<TagLib::ID3v1::Tag*>(tag))
		for (auto& [key, values] : fitting)
			for (std::string& value : values) {
				if (key == "TRACKNUMBER") value = value.substr(0, value.find('/'));
				if (key == "DATE" && value.size() > 4 && std::all_of(value.begin(), value.begin() + 4, [](unsigned char c) { return std::isdigit(c); })) value.resize(4);
			}
	edit_map(own, fitting, true);
	tag->setProperties(own);
}

// The 128 bytes of an ID3v1 tag, which are a file's last; empty: it ends otherwise.
constexpr unsigned kOldTag = 128;
TagLib::ByteVector old_tag_of(TagLib::IOStream& stream) {
	if (stream.length() < (TagLib::offset_t)kOldTag) return {};
	stream.seek(-(TagLib::offset_t)kOldTag, TagLib::IOStream::End);
	const TagLib::ByteVector tag = stream.readBlock(kOldTag);
	return tag.size() == kOldTag && tag.startsWith("TAG") ? tag : TagLib::ByteVector();
}

// Whether it is one to TagLib, which writes it anew then: with a comment of 28 letters at most, the zeros of a
// track that has no number behind it, and nothing at all of one that says nothing.
bool has_old_tag(TagLib::File* file) {
	using namespace TagLib;
	if (const auto* f = dynamic_cast<MPEG::File*>(file)) return f->hasID3v1Tag();
	if (const auto* f = dynamic_cast<TrueAudio::File*>(file)) return f->hasID3v1Tag();
	if (const auto* f = dynamic_cast<FLAC::File*>(file)) return f->hasID3v1Tag();
	if (const auto* f = dynamic_cast<APE::File*>(file)) return f->hasID3v1Tag();
	if (const auto* f = dynamic_cast<WavPack::File*>(file)) return f->hasID3v1Tag();
	if (const auto* f = dynamic_cast<MPC::File*>(file)) return f->hasID3v1Tag();
	return false;
}

// The same tag with the names in it that were asked about, and every other byte as it is. A track's number lies
// in the comment's last two bytes, and goes there only where the comment leaves them free.
TagLib::ByteVector old_tag_with(const TagLib::ByteVector& was, const Edits& edits) {
	TagLib::ID3v1::Tag names;
	edit_other(&names, edits);
	const TagLib::ByteVector is = names.render();
	TagLib::ByteVector out = was;
	const auto take = [&](unsigned from, unsigned to) { std::copy(is.begin() + from, is.begin() + to, out.begin() + from); };
	for (const auto& [key, values] : edits) {
		if (key == "TITLE") take(3, 33);
		if (key == "ARTIST") take(33, 63);
		if (key == "ALBUM") take(63, 93);
		if (key == "DATE") take(93, 97);
		if (key == "GENRE") take(127, 128);
		if (key == "TRACKNUMBER" && was[125] == 0) take(126, 127);
	}
	return out;
}

// A rating in an ID3v2 tag's POPM frames: each that is there gets it in its owner's scale
// (Traktor's own, else the one Windows Explorer reads), keeping its owner and counter; without
// one, a frame with no owner is added, as Kid3 and Strawberry do. `rating` below 0: untouched.
// True if a frame was added.
bool edit_popm(TagLib::ID3v2::Tag* tag, int rating) {
	using namespace TagLib;
	if (!tag || rating < 0) return false;
	bool any = false;
	for (ID3v2::Frame* frame : tag->frameList("POPM"))
		if (auto* popm = dynamic_cast<ID3v2::PopularimeterFrame*>(frame)) {
			any = true;
			if (text(popm->email()) == kTraktor) popm->setRating(rating <= 0 ? 0 : 51 * ((rating + 1) / 2));
			else popm->setRating(popm_from_rating(rating));
		}
	if (any || rating == 0) return false;
	auto* popm = new ID3v2::PopularimeterFrame();
	popm->setRating(popm_from_rating(rating));
	tag->addFrame(popm);
	return true;
}

// The tags in which TagLib sees texts, as tag_texts.h calls them.
std::vector<std::string> tags_with_texts(TagLib::File* file) {
	using namespace TagLib;
	std::vector<std::string> out;
	if (const ID3v2::Tag* id3 = id3_of(file))
		for (const ID3v2::Frame* frame : id3->frameList())
			if (frame->frameID().startsWith("T") && !frame->toString().isEmpty()) {
				out.push_back("ID3v2");
				break;
			}
	const auto* wav = dynamic_cast<RIFF::WAV::File*>(file);
	if (wav && wav->hasInfoTag() && !wav->InfoTag()->fieldListMap().isEmpty()) out.push_back("INFO");
	if (dynamic_cast<Ogg::File*>(file) && !props_of(file->properties()).empty()) out.push_back("comments");
	const APE::Tag* ape = nullptr;
	if (auto* f = dynamic_cast<MPEG::File*>(file); f && f->hasAPETag()) ape = f->APETag();
	if (auto* f = dynamic_cast<APE::File*>(file); f && f->hasAPETag()) ape = f->APETag();
	if (auto* f = dynamic_cast<WavPack::File*>(file); f && f->hasAPETag()) ape = f->APETag();
	if (auto* f = dynamic_cast<MPC::File*>(file); f && f->hasAPETag()) ape = f->APETag();
	if (ape && !props_of(ape->properties()).empty()) out.push_back("APE");
	if (auto* mp4 = dynamic_cast<MP4::File*>(file); mp4 && mp4->tag() && !props_of(mp4->properties()).empty()) out.push_back("MP4");
	return out;
}

// The genres a frame of them names: "(17)", "17" and "Rock" are one, "(17)(4)Live" is three, 255 is none. A
// bracket with anything else in it is a genre's own ("(Indie)", "(80s) Pop"), as is one written twice ("((Foo)").
std::vector<std::string> genres_in(const std::string& frame) {
	std::vector<std::string> out;
	const auto number_of = [](const std::string& one) {
		const bool figures = !one.empty() && one.size() <= 3 && std::all_of(one.begin(), one.end(), [](unsigned char c) { return std::isdigit(c); });
		const int number = figures ? std::atoi(one.c_str()) : -1;
		return number <= 255 ? number : -1;
	};
	const auto put = [&](const std::string& one) {
		const int number = number_of(one);
		const std::string named = number >= 0 ? text(TagLib::ID3v1::genre(number)) : std::string();
		if (!one.empty() && number != 255) out.push_back(named.empty() ? one : named);
	};
	size_t at = 0;
	while (at < frame.size() && frame[at] == '(') {
		const size_t end = frame.find(')', at);
		if (end == std::string::npos) break;
		const std::string inside = frame.substr(at + 1, end - at - 1);
		if (number_of(inside) < 0 && inside != "RX" && inside != "CR") break;
		put(inside);
		at = end + 1;
	}
	std::string rest = frame.substr(at);
	if (rest.starts_with("((")) rest.erase(0, 1);
	// Several are written in one frame by some, and by the library that writes tags.
	for (size_t from = 0; from <= rest.size();) {
		const size_t end = std::min(rest.find('/', from), rest.size());
		put(trimmed(rest.substr(from, end - from)));
		from = end + 1;
	}
	return out;
}

// Whether a frame that is not there any more as it was is said in another way: a genre by its name, the
// parts of a date in one or in parts, the people of the older version by the newer one's names; or is a size,
// which is not true any more.
bool said_otherwise(const TagText& t, const std::vector<TagText>& is) {
	const auto any = [&](const std::vector<std::string>& frames, const auto& says) {
		return std::any_of(is.begin(), is.end(), [&](const TagText& now) { return now.tag == t.tag && now.readable && std::find(frames.begin(), frames.end(), now.name) != frames.end() && says(now.text); });
	};
	const auto holds = [&](const std::string& piece) { return [piece](const std::string& now) { return now.find(piece) != std::string::npos; }; };
	if (t.name == "TSIZ") return true;
	if (t.name == "TCON") {
		std::vector<std::string> have;
		for (const TagText& now : is)
			if (now.tag == t.tag && now.name == t.name)
				for (std::string& one : genres_in(now.text)) have.push_back(std::move(one));
		const std::vector<std::string> all = genres_in(t.text);
		return std::all_of(all.begin(), all.end(), [&](const std::string& one) { return std::find(have.begin(), have.end(), one) != have.end(); });
	}
	if (t.name == "IPLS" || t.name == "TIPL" || t.name == "TMCL") return any({"IPLS", "TIPL", "TMCL"}, [&](const std::string& now) { return now == t.text; });
	if (t.name == "TYER" || t.name == "TDRC") return any({"TYER", "TDRC"}, holds(t.text));
	if (t.name == "TORY" || t.name == "TDOR") return any({"TORY", "TDOR"}, holds(t.text));
	if (t.name == "TRDA") return any({"TRDA", "TYER", "TDRC"}, holds(t.text));
	const bool four = t.text.size() == 4 && std::all_of(t.text.begin(), t.text.end(), [](unsigned char c) { return std::isdigit(c); });
	if (t.name == "TDAT") return four && any({"TDRC"}, holds("-" + t.text.substr(2, 2) + "-" + t.text.substr(0, 2)));
	if (t.name == "TIME") return four && any({"TDRC"}, holds("T" + t.text.substr(0, 2) + ":" + t.text.substr(2, 2)));
	return false;
}

// A tag's name for a reason: MP4's are Latin letters of one byte.
std::string shown(const std::string& name) { return valid_utf8(name) ? name : text(TagLib::String(name, TagLib::String::Latin1)); }

// The first text of the file's tags (as our own reader finds them, tag_texts.h) that the copy no
// longer has, apart from those that were to be written; empty: there is none.
std::string text_lost(const std::vector<TagText>& was, const std::vector<TagText>& is, const Edits& edits, const std::vector<std::string>& my_frames,
                      const std::vector<std::string>& my_atoms, bool rating, size_t pictures) {
	// The names that can be written, as a WAV file's list has them.
	static const std::map<std::string, std::string> info = {{"TITLE", "INAM"}, {"ARTIST", "IART"}, {"ALBUM", "IPRD"}, {"COMPOSER", "IMUS"},
	                                                        {"GENRE", "IGNR"}, {"DATE", "ICRD"}, {"TRACKNUMBER", "IPRT"}};
	const auto among = [](const std::vector<std::string>& names, const std::string& name) { return std::find(names.begin(), names.end(), name) != names.end(); };
	const auto asked = [&](const TagText& t) {
		if (t.tag == "ID3v2") return among(my_frames, t.name);
		if (t.tag == "MP4") return among(my_atoms, lower_text(t.name)) || (rating && holds_a_rating(t.name));
		for (const auto& [key, values] : edits) {
			if (t.tag != "INFO" && t.name == key) return true;
			if (const auto id = info.find(key); t.tag == "INFO" && id != info.end() && t.name == id->second) return true;
		}
		return false;
	};
	const auto is_picture = [](const TagText& t) { return t.tag == "comments" && (t.name == "METADATA_BLOCK_PICTURE" || t.name == "COVERART"); };
	const bool pictures_seen = (size_t)std::count_if(was.begin(), was.end(), is_picture) <= pictures;     // and so compared as pictures
	for (const TagText& t : was) {
		if (asked(t) || (is_picture(t) && pictures_seen)) continue;
		const bool there = std::any_of(is.begin(), is.end(), [&](const TagText& now) {
			return now.tag == t.tag && now.text == t.text && now.readable == t.readable && (now.name == t.name || t.name.size() == 3);      // (a frame of the oldest version gets another name)
		});
		if (!there && !(t.readable && t.tag == "ID3v2" && said_otherwise(t, is))) return t.readable ? "its other tags would not all stay as they are (" + shown(t.name) + ")" : "it holds a text in letters that cannot be read, which would be lost (" + shown(t.name) + ")";
	}
	return {};
}

// The tags set and the file written. `rest`: what the file's main tag has no place for.
// `popm`: a rating for the POPM frames of an ID3v2 tag (-1: none); `popm_added` says whether a
// frame had to be added for it.
std::string rating_fraction(int rating);

// An MP4 tag, atom by atom: only the atoms of the names asked about, each under the name the file
// has for it. Not the list of names as a whole (MP4::Tag::setProperties()): that writes every
// freeform atom back under its name in capitals beside the one that is there, so that iTunes'
// "iTunNORM" and "iTunSMPB" and Strawberry's "FMPS_Rating" came twice, and a gain written over
// foobar2000's "replaygain_track_gain" left that one with the old value.
void edit_mp4(TagLib::MP4::Tag* tag, const Edits& edits, TagLib::PropertyMap& rest) {
	using namespace TagLib;
	const MP4::ItemFactory* factory = MP4::ItemFactory::instance();
	// The names of the atoms the file has of it, in whatever letters.
	const auto spellings = [&](const ByteVector& made) {
		std::vector<String> found;
		const std::string wanted = lower_text(atom_bytes(made));
		for (const auto& [name, item] : tag->itemMap())
			if (lower_text(atom_bytes(name)) == wanted) found.push_back(name);
		return found;
	};
	for (const auto& [key, values] : edits) {
		const String k(key, String::UTF8);
		const ByteVector made = factory->nameForPropertyKey(k);
		if (made.isEmpty()) {
			if (!values.empty()) rest.insert(k, list_of(values));
			continue;
		}
		std::vector<String> there = spellings(made);
		if (values.empty()) {
			for (const String& name : there) tag->removeItem(name);
			continue;
		}
		const auto [name, item] = factory->itemFromProperty(k, list_of(values));
		if (!item.isValid()) {
			rest.insert(k, list_of(values));
			continue;
		}
		// A new atom of a rating gets the spelling Strawberry looks for (TagLib's would be "FMPS_RATING").
		String atom = !there.empty() ? there.front() : key == "FMPS_RATING" ? String("----:com.apple.iTunes:FMPS_Rating") : String(name, String::Latin1);
		for (size_t i = 1; i < there.size(); ++i) tag->removeItem(there[i]);   // the name once
		tag->setItem(atom, item);
	}
}

// MP4's own atom for a rating, "rate" (Kid3's: a hundred for five stars), where it is there: as
// text or as a number, as it was; taken out for no rating. `rating` below 0: untouched.
void edit_mp4_rate(TagLib::MP4::Tag* tag, int rating) {
	using namespace TagLib;
	if (!tag || rating < 0 || !tag->contains("rate")) return;
	if (rating <= 0) {
		tag->removeItem("rate");
		return;
	}
	const MP4::Item old = tag->item("rate");
	if (old.type() == MP4::Item::Type::StringList) tag->setItem("rate", MP4::Item(StringList(String(std::to_string(rating * 10)))));
	else tag->setItem("rate", MP4::Item(rating * 10));
}

// WMA's ratings: "WM/SharedUserRating" (Windows': 1, 25, 50, 75, 99 for one to five whole stars)
// and Strawberry's "FMPS/Rating" (a fraction), each where it is; where neither is, the first, and
// the second too for half a star, which the first cannot say. The fraction with two figures behind the
// point, which no other program writes: so a rating Windows gives later is known for the newer (rating_in in tags.cpp).
// Taken out for no rating. `rating` below 0: untouched.
void edit_asf_rating(TagLib::ASF::Tag* tag, int rating) {
	using namespace TagLib;
	if (!tag || rating < 0) return;
	const bool shared = tag->contains("WM/SharedUserRating"), fmps = tag->contains("FMPS/Rating");
	if (rating <= 0) {
		if (shared) tag->removeItem("WM/SharedUserRating");
		if (fmps) tag->removeItem("FMPS/Rating");
		return;
	}
	if (fmps || rating % 2 == 1) tag->setAttribute("FMPS/Rating", ASF::Attribute(String(rating == 10 ? std::string("1.00") : "0." + std::to_string(rating) + "0", String::UTF8)));
	if (shared || !fmps) {
		static const unsigned kStars[] = {0, 1, 25, 50, 75, 99};
		tag->setAttribute("WM/SharedUserRating", ASF::Attribute(kStars[(rating + 1) / 2]));
	}
}

// `own_rating`: a rating for where MP4 and WMA keep one outside their list of names (-1: none).
bool set_and_save(TagLib::File* file, const TagLib::PropertyMap& wanted, const Edits& edits, const Custom& custom, TagLib::PropertyMap& rest, int popm,
                  bool& popm_added, int own_rating) {
	using namespace TagLib;
	popm_added = false;
	// Not File::setProperties() and save() as they are: for several kinds of file those fill in
	// and write a second, older tag the file never had (an ID3v1 tag at the end of an MP3, an
	// INFO list in a WAV file), and write ID3v2.4 where the file has ID3v2.3. (An ID3v1 tag that is there
	// gets its names behind all this, byte by byte: old_tag_with.)
	if (auto* f = dynamic_cast<MPEG::File*>(file)) {
		const bool ape = f->hasAPETag();
		edit_id3(file, f->ID3v2Tag(true), wanted, edits, custom, rest);
		popm_added = edit_popm(f->ID3v2Tag(), popm);
		if (ape) edit_other(f->APETag(), edits);
		return f->save(MPEG::File::ID3v2 | (ape ? MPEG::File::APE : 0), File::StripNone, custom.version, File::DoNotDuplicate);
	}
	if (auto* f = dynamic_cast<RIFF::WAV::File*>(file)) {
		const bool info = f->hasInfoTag();
		edit_id3(file, f->ID3v2Tag(), wanted, edits, custom, rest);
		popm_added = edit_popm(f->ID3v2Tag(), popm);
		if (info) edit_other(f->InfoTag(), edits);
		return f->save(info ? RIFF::WAV::File::AllTags : RIFF::WAV::File::ID3v2, File::StripNone, custom.version);
	}
	if (auto* f = dynamic_cast<RIFF::AIFF::File*>(file)) {
		edit_id3(file, f->tag(), wanted, edits, custom, rest);
		popm_added = edit_popm(f->tag(), popm);
		return f->save(custom.version);
	}
	if (auto* f = dynamic_cast<DSF::File*>(file)) {
		edit_id3(file, f->tag(), wanted, edits, custom, rest);
		popm_added = edit_popm(f->tag(), popm);
		return f->save(custom.version);
	}
	if (auto* f = dynamic_cast<DSDIFF::File*>(file)) {
		const bool own = f->hasDIINTag();                      // the format's own two texts: title and artist
		edit_id3(file, f->ID3v2Tag(true), wanted, edits, custom, rest);
		popm_added = edit_popm(f->ID3v2Tag(), popm);
		if (own) edit_other(f->DIINTag(), edits);
		return f->save(DSDIFF::File::ID3v2 | (own ? DSDIFF::File::DIIN : 0), File::StripNone, custom.version);
	}
	if (auto* f = dynamic_cast<TrueAudio::File*>(file)) {
		edit_id3(file, f->ID3v2Tag(true), wanted, edits, custom, rest);
		popm_added = edit_popm(f->ID3v2Tag(), popm);
		return f->save();
	}
	// The other kinds of tag are a list of names and values and nothing besides: handing
	// TagLib the list as it should be changes what differs and leaves the rest.
	if (auto* f = dynamic_cast<FLAC::File*>(file)) {
		rest = f->xiphComment(true)->setProperties(wanted);
		return f->save();
	}
	if (auto* f = dynamic_cast<APE::File*>(file)) {
		rest = f->APETag(true)->setProperties(wanted);
		return f->save();
	}
	if (auto* f = dynamic_cast<WavPack::File*>(file)) {
		rest = f->APETag(true)->setProperties(wanted);
		return f->save();
	}
	if (auto* f = dynamic_cast<MPC::File*>(file)) {
		rest = f->APETag(true)->setProperties(wanted);
		return f->save();
	}
	if (auto* f = dynamic_cast<MP4::File*>(file)) {
		edit_mp4(f->tag(), edits, rest);
		edit_mp4_rate(f->tag(), own_rating);
		return f->save();
	}
	// One tag, one way to write it: Ogg, WMA.
	rest = file->setProperties(wanted);
	if (auto* f = dynamic_cast<ASF::File*>(file)) edit_asf_rating(f->tag(), own_rating);
	return file->save();
}

// Whether the file's kind keeps its tags in ID3v2 (a rating goes into POPM there), in a list of
// names and values that takes FMPS_RATING (Vorbis comments, APE tags), in MP4's atoms (the
// freeform FMPS_Rating and RATING through the list, "rate" by itself) or in WMA's attributes;
// else a rating is not written.
enum class RatingHome { Id3, List, Mp4, Asf, None };

RatingHome rating_home(TagLib::File* file) {
	using namespace TagLib;
	if (dynamic_cast<MPEG::File*>(file) || dynamic_cast<RIFF::WAV::File*>(file) || dynamic_cast<RIFF::AIFF::File*>(file) || dynamic_cast<DSF::File*>(file) ||
	    dynamic_cast<DSDIFF::File*>(file) || dynamic_cast<TrueAudio::File*>(file))
		return RatingHome::Id3;
	if (dynamic_cast<FLAC::File*>(file) || dynamic_cast<Ogg::File*>(file) || dynamic_cast<APE::File*>(file) || dynamic_cast<WavPack::File*>(file) ||
	    dynamic_cast<MPC::File*>(file))
		return RatingHome::List;
	if (dynamic_cast<MP4::File*>(file)) return RatingHome::Mp4;
	if (dynamic_cast<ASF::File*>(file)) return RatingHome::Asf;
	return RatingHome::None;
}

// A rating as a fraction, always with a point ("1.0", not "1": a reader that guesses would take
// that for one star).
std::string rating_fraction(int rating) {
	std::string s = plain_number(rating / 10.0, 2);
	if (s.find('.') == std::string::npos) s += ".0";
	return s;
}

// A rating of 0 to 10 in the form an existing value has: a fraction (FMPS, "0.8"), stars up to
// five ("4", "4.5"), a hundred (Kid3's RATING), or POPM's scale. Tenths become hundredths: "4"
// in tenths would read as four stars.
std::string rating_like(const std::string& old, int rating) {
	std::string s = trimmed(old);
	std::replace(s.begin(), s.end(), ',', '.');
	size_t used = 0;
	const double v = parse_number(s, 0, &used);
	const bool fraction = used == 0 || (s.find('.') != std::string::npos && v <= 1.0);
	if (fraction) return rating_fraction(rating);
	if (v <= 5) return rating % 2 ? std::to_string(rating / 2) + ".5" : std::to_string(rating / 2);
	if (v <= 100) return std::to_string(rating * 10);
	return std::to_string(popm_from_rating(rating));
}

// The edits that give the file's list of tags the rating: every rating it holds already
// (FMPS_RATING, RATING, RATING:<who>) in its own form; none, and a list of names that takes
// one: FMPS_RATING. 0 takes them out.
void rating_edits(const TagLib::PropertyMap& map, int rating, RatingHome home, Edits& edits, std::vector<std::string>& keys) {
	bool any = false;
	for (const auto& [key, values] : map) {
		const std::string name = text(key);
		if (name != "FMPS_RATING" && name != "RATING" && name.rfind("RATING:", 0) != 0) continue;
		any = true;
		keys.push_back(name);
		const std::string old = values.isEmpty() ? std::string() : text(values.front());
		if (rating <= 0) edits.emplace_back(name, std::vector<std::string>());
		else edits.emplace_back(name, std::vector<std::string>{name == "RATING" ? rating_like(old, rating) : rating_fraction(rating)});
	}
	if (!any && rating > 0 && home == RatingHome::List) {
		keys.push_back("FMPS_RATING");
		edits.emplace_back("FMPS_RATING", std::vector<std::string>{rating_fraction(rating)});
	}
}

// The new value of a number's tag: the number, and "of how many" if the old value said that.
std::string with_total(const std::string& old, int number) {
	size_t at = 0;
	while (at < old.size() && std::isspace((unsigned char)old[at])) ++at;
	while (at < old.size() && std::isdigit((unsigned char)old[at])) ++at;
	std::string total = old.substr(at);
	const bool plain = total.size() > 1 && total[0] == '/' && std::all_of(total.begin() + 1, total.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
	return std::to_string(number) + (plain ? total : std::string());
}

}  // namespace

// A gain or peak in the form taggers write it: "+1.20 dB", "-6.48 dB" (metaflac's form); a
// peak with six figures behind the point; an Opus gain as a whole count of 1/256 dB.
std::string gain_text(double db) {
	char text[32];
	const double r = std::round(db * 100.0) / 100.0;
	const auto [end, error] = std::to_chars(text, text + sizeof text, std::fabs(r), std::chars_format::fixed, 2);
	return (r < 0 ? "-" : "+") + (error == std::errc() ? std::string(text, end) : std::string("0.00")) + " dB";
}

std::string peak_text(double peak) {
	char text[32];
	const auto [end, error] = std::to_chars(text, text + sizeof text, std::max(0.0, peak), std::chars_format::fixed, 6);
	return error == std::errc() ? std::string(text, end) : std::string("0.000000");
}

std::string r128_text(double replaygain_db) {
	const double q = std::round((replaygain_db - kR128Below) * 256.0);
	return std::to_string((long)std::clamp(q, -32768.0, 32767.0));
}


bool takes_names(std::string_view path, std::string* why_not) {
	const std::string ending = lower_ending(path);
	const auto no = [&](const char* why) {
		if (why_not) *why_not = why;
		return false;
	};
	if (ending == ".iso") return no("a disc image is never written to");
	if (ending == ".cue" || ending == ".m3u" || ending == ".m3u8") return no("it is a list of tracks, not music");
	// The kinds TagLib writes tags of.
	static const char* const known[] = {".flac", ".mp3", ".mp2", ".m4a", ".m4b", ".mp4", ".aac", ".ogg", ".oga", ".opus", ".spx", ".wv",  ".ape", ".mpc",
	                                    ".tta",  ".wav", ".aiff", ".aif", ".aifc", ".dsf", ".dff", ".wma", ".asf"};
	for (const char* k : known)
		if (ending == k) return true;
	return no("names cannot be written into this kind of file");
}

std::vector<std::string> names_missing(const std::string& path, const std::vector<NameChange>& changes, std::string* problem) {
	std::vector<std::string> out;
	Tags tags;
	std::string error;
	if (!read_tags(path, tags, nullptr, nullptr, &error)) {
		if (problem) *problem = "its tags cannot be read";
		return out;
	}
	const FileKind kind = kind_of(path);
	for (const NameChange& c : changes) {
		const Field* f = field_called(c.field);
		const std::string value = trimmed(c.value);
		if (f && !says(tags, *f, value, kind) && !says_the_star_above(path, *f, value)) out.push_back(c.field);
	}
	return out;
}

bool same_audio(const std::string& one, const std::string& other, std::string* problem, const std::function<bool()>& cancelled) {
	const auto no = [&](const std::string& why) {
		if (problem) *problem = why;
		return false;
	};
	try {
		TrackRef a, b;
		a.path = one;
		b.path = other;
		const std::unique_ptr<Source> x = open_source(a), y = open_source(b);
		const AudioFormat& fx = x->format();
		const AudioFormat& fy = y->format();
		if (!fx.same_stream_format(fy) || fx.bits != fy.bits || x->codec() != y->codec()) return no("the copy holds another kind of audio");
		const size_t frame = std::max<size_t>(1, fx.frame_bytes());
		std::vector<uint8_t> p, q, piece(std::max<size_t>(1 << 18, frame * 64));
		bool end_p = false, end_q = false;
		uint64_t total = 0;
		const auto more = [&](Source& from, std::vector<uint8_t>& to, bool& ended) {
			if (ended || to.size() >= piece.size()) return;
			size_t n = from.read(piece.data(), piece.size());
			// Audio that becomes another kind (a recording that changes its rate) is compared on
			// to its end, not to the change.
			for (double at = 0; n == 0 && from.again() && from.go_on(at);) n = from.read(piece.data(), piece.size());
			if (n == 0) ended = true;
			else to.insert(to.end(), piece.begin(), piece.begin() + (ptrdiff_t)n);
		};
		for (;;) {
			if (cancelled && cancelled()) return no("stopped");
			more(*x, p, end_p);
			more(*y, q, end_q);
			const size_t common = std::min(p.size(), q.size());
			if (common > 0) {
				if (std::memcmp(p.data(), q.data(), common) != 0) {
					const auto where = (uint64_t)(std::mismatch(p.begin(), p.begin() + (ptrdiff_t)common, q.begin()).first - p.begin());
					const double at = fx.rate > 0 ? (double)((total + where) / frame) / (fx.kind == SampleKind::DSD ? fx.rate / 8.0 : (double)fx.rate) : 0;
					return no("the copy's audio differs from the file's about " + std::to_string((int)at) + " seconds in");
				}
				p.erase(p.begin(), p.begin() + (ptrdiff_t)common);
				q.erase(q.begin(), q.begin() + (ptrdiff_t)common);
				total += common;
			}
			if ((end_p && p.empty() && !q.empty()) || (end_q && q.empty() && !p.empty())) return no("the copy's audio is not as long as the file's");
			if (end_p && end_q && p.empty() && q.empty()) break;
		}
		if (x->damaged_frames() != y->damaged_frames()) return no("the copy does not read like the file");
		if (total == 0) return no("no audio could be read from it to compare");
		return true;
	} catch (const std::exception& e) {
		return no(std::string("the audio could not be compared: ") + e.what());
	}
}

NamesWrite prepare_names(const std::string& path, const std::vector<NameChange>& changes, const std::function<bool()>& cancelled, const std::string& copy) {
	NamesWrite out;
	std::unique_ptr<WorkingFile> work;             // the copy, written through this opening alone, and gone with it
	const auto fail = [&](const std::string& why) {
		work.reset();
		out.copy.clear();
		out.ok = false;
		out.same = false;
		out.written.clear();
		out.problem = why;
		return out;
	};
	const auto stopped = [&] { return cancelled && cancelled(); };
	try {
		std::string why;
		if (!takes_names(path, &why)) return fail(why);
		std::error_code ec;
		const fs::path real = fs::canonical(fs::path(path), ec);
		if (ec) return fail("it is not there");
		out.file = real.generic_string();
		if (!mark_of(out.file, out.seen)) return fail("it is not a file");

		// What it says now, and what is left to write.
		Tags before;
		if (!read_tags(out.file, before, nullptr, nullptr, &why)) return fail("its tags cannot be read");
		const FileKind kind = kind_of(out.file);
		std::vector<std::pair<const Field*, std::string>> todo;
		for (const NameChange& change : changes) {
			const Field* f = field_called(change.field);
			if (!f) return fail("\"" + change.field + "\" is not a name that can be written");
			const std::string value = trimmed(change.value);
			if (value.find('\n') != std::string::npos || value.find('\r') != std::string::npos) return fail("a name cannot have a line break in it");
			if (f->kind == Field::Gain || f->kind == Field::Peak) {
				size_t used = 0;
				const double v = parse_number(value, 0, &used);
				if (used != value.size() || !std::isfinite(v) || std::fabs(v) > 100.0 || (f->kind == Field::Peak && v < 0)) return fail("\"" + value + "\" is no " + f->name);
				if (kind.dsd) return fail("other players make PCM of DSD at levels of their own, so the loudness measured here would not fit what they play");
			}
			if (f->kind == Field::Rating) out.rating = before.rating;
			if (!says(before, *f, value, kind) && !says_the_star_above(out.file, *f, value)) todo.emplace_back(f, value);
		}
		if (todo.empty()) {
			out.ok = true;
			out.same = true;
			return out;
		}

		if (out.seen.names > 1) return fail("it has a second name on the disk (a hard link), which would keep the old file");
		if (!may_be_written(out.file)) return fail("it is protected against writing");
		if (!folder_takes_files(real.parent_path().generic_string())) return fail("its folder cannot be written to");
		const fs::space_info room = fs::space(real.parent_path(), ec);
		if (!ec && room.available < out.seen.size + (uint64_t)(8u << 20)) return fail("there is not enough room on the disk for a copy of it");
		if (stopped()) return fail("stopped");

		if (!copy.empty() && !is_working_copy_name(copy, out.file)) return fail("a copy cannot be made under that name");
		work = WorkingFile::copy(out.file, copy.empty() ? working_copy_name(out.file) : copy, &why);
		if (!work) return fail(why);
		out.copy = work->name();
		// Can the file be changed here without its mark telling? On FAT, where only the one time is kept that every
		// program may set back: then what it holds is looked at, before and after.
		std::string held;
		FileMark back;
		fs::last_write_time(out.copy, fs::file_time_type::clock::now() - std::chrono::hours(48), ec);
		if (ec || !work->mark(back) || back.changed == back.written) held = sum_of(out.file);
		if (stopped()) return fail("stopped");

		// What its tags say by our own reading: nothing of it may be missing from the copy (see 2 below).
		std::vector<TagText> texts;
		if (!read_tag_texts(out.file, texts, &why)) return fail(why);
		Look was, is;
		Props wanted_props;
		std::vector<std::string> my_keys, my_frames, my_atoms;
		Edits edits;
		bool own_flac = false;                       // a FLAC file's comments, written by our own writer (flac_tags.h)
		int popm = -1;                               // a rating for the POPM frames of an ID3v2 tag
		bool popm_added = false;
		int own_rating = -1;                         // for MP4's "rate" and WMA's attributes
		bool rating = false;                         // a rating is being written
		CheckedStream stream(work->file(), work->name());
		TagLib::ByteVector old_tag;                  // the ID3v1 tag at its end, as it is to be
		{
			// The copy is the file, so far: what is read here is what the file holds.
			TagLib::FileRef ref(&stream, true, TagLib::AudioProperties::Average);
			if (ref.isNull() || !ref.file() || !ref.file()->isValid()) return fail("its tags cannot be read");
			TagLib::File* file = ref.file();
			if (has_old_tag(file)) old_tag = old_tag_of(stream);
			const Custom custom = custom_of(file);
			if (!custom.problem.empty()) return fail(custom.problem);
			for (const std::string& tag : tags_with_texts(file))
				if (std::none_of(texts.begin(), texts.end(), [&](const TagText& t) { return t.tag == tag; })) return fail("its tags do not lie where they can be looked at");
			TagLib::PropertyMap wanted = file->properties();
			for (const auto& [field, value] : todo) {
				if (field->kind == Field::Rating) {
					const RatingHome home = rating_home(file);
					if (home == RatingHome::None) return fail("a rating cannot be written into this kind of file yet");
					const int stars = std::min(number_in(value), 10);
					out.written.push_back(field->name);
					rating = true;
					if (home == RatingHome::Asf) {
						own_rating = stars;            // its attributes are no names of the list
						continue;
					}
					// MP4: the freeform atoms through the list (an FMPS_Rating added where it has no
					// rating at all), "rate" by itself.
					const bool rate_atom = home == RatingHome::Mp4 && dynamic_cast<TagLib::MP4::File*>(file)->tag()->contains("rate");
					rating_edits(wanted, stars, home == RatingHome::Mp4 ? (rate_atom ? RatingHome::None : RatingHome::List) : home, edits, my_keys);
					if (home == RatingHome::Id3) popm = stars;
					if (home == RatingHome::Mp4) own_rating = stars;
					continue;
				}
				if (field->kind == Field::Gain || field->kind == Field::Peak) {
					const double v = parse_number(value);
					const bool track = std::string(field->name).rfind("track", 0) == 0;
					const std::string key = !kind.opus ? field->key : track ? "R128_TRACK_GAIN" : "R128_ALBUM_GAIN";
					my_keys.push_back(key);
					out.written.push_back(field->name);
					edits.emplace_back(key, std::vector<std::string>{field->kind == Field::Peak ? peak_text(v) : kind.opus ? r128_text(v) : gain_text(v)});
					continue;
				}
				const TagLib::String key(field->key);
				my_keys.push_back(field->key);
				out.written.push_back(field->name);
				for (const char* stale : field->stale)
					if (wanted.contains(TagLib::String(stale))) edits.emplace_back(stale, std::vector<std::string>());
				std::vector<std::string> values;
				if (field->kind == Field::Number) {
					const int number = number_in(value);
					const std::string old = wanted.contains(key) && !wanted[key].isEmpty() ? text(wanted[key].front()) : std::string();
					if (number > 0) values.push_back(with_total(old, number));
				} else if (field->kind == Field::Names) {
					const std::vector<std::string> names = names_in(value);
					// One by one where the file does that already or its kind of tag has the custom; else in one value.
					const bool one_by_one = names.size() > 1 && (custom.many || (wanted.contains(key) && wanted[key].size() > 1));
					if (one_by_one) values = names;
					else if (!names.empty()) values.push_back(joined(names));
				} else if (!value.empty()) {
					values.push_back(value);
				}
				edits.emplace_back(field->key, std::move(values));
			}
			edit_map(wanted, edits, false);
			// (At a FLAC file's end it is no tag anybody reads its names from, and keeps what it says.)
			if (!old_tag.isEmpty() && !dynamic_cast<TagLib::FLAC::File*>(file)) old_tag = old_tag_with(old_tag, edits);
			wanted_props = props_of(wanted);
			my_frames = frames_of(edits);
			my_atoms = atoms_of(edits);
			was = look_at(file, ref.audioProperties(), my_frames, rating, my_atoms);
			// A FLAC file whose names are read from its block of comments: that block is written here, not by TagLib.
			if (auto* flac = dynamic_cast<TagLib::FLAC::File*>(file))
				own_flac = flac->hasXiphComment() && props_of(flac->xiphComment()->properties()) == props_of(file->properties());
			if (!own_flac) {
				TagLib::PropertyMap rest;
				if (!set_and_save(file, wanted, edits, custom, rest, popm, popm_added, own_rating)) return fail("the tags could not be written into the copy beside it");
				for (const std::string& key : my_keys)
					if (rest.contains(TagLib::String(key))) return fail("this kind of file has no tag for that name (" + key + ")");
			}
		}
		if (own_flac && !rewrite_flac_comments(out.file, work->file(), edits, &why)) return fail(why);
		if (!own_flac && !old_tag.isEmpty()) {
			// In the place of the one TagLib made, or where it left it out.
			stream.seek(old_tag_of(stream).isEmpty() ? 0 : -(TagLib::offset_t)kOldTag, TagLib::IOStream::End);
			stream.writeBlock(old_tag);
		}
		stream.close();                              // throws where anything of it was not read or written
		if (stopped()) return fail("stopped");

		// 1. The names read back as they were asked for, by the library's own reader. (Through the same opening: TagLib
		// opens no file on Windows that is open for writing.)
		CheckedStream written(work->file(), work->name());
		Tags after;
		if (!read_tags(written, after, nullptr, nullptr, &why)) return fail("the copy's tags cannot be read back");
		if (rating) out.rating = after.rating;
		for (const auto& [field, value] : todo)
			if (!says(after, *field, value, kind) && !says_the_star_above(written, *field, value)) return fail(std::string("written into this kind of file, the ") + field->name + " would not read back as it was typed");
		// 2. Everything else is as it was.
		{
			written.seek(0);
			TagLib::FileRef ref(&written, true, TagLib::AudioProperties::Average);
			if (ref.isNull() || !ref.file() || !ref.file()->isValid()) return fail("the copy's tags cannot be read back");
			is = look_at(ref.file(), ref.audioProperties(), my_frames, rating, my_atoms);
		}
		written.close();
		if (popm_added && was.has_frames) {
			// The one frame that was to come: no owner, no count.
			was.frames.push_back("POPM=\x01" "0");
			std::sort(was.frames.begin(), was.frames.end());
		}
		if (is.props != wanted_props) {
			std::string which;
			for (const auto& [key, values] : wanted_props)
				if (which.empty() && (!is.props.count(key) || is.props.at(key) != values)) which = key;
			for (const auto& [key, values] : is.props)
				if (which.empty() && !wanted_props.count(key)) which = key;
			if (std::find(my_keys.begin(), my_keys.end(), which) != my_keys.end()) return fail("this kind of file would not keep the name as it was typed (" + which + ")");
			return fail("its other tags would not all stay as they are (" + which + ")");
		}
		for (const std::string& thing : was.beyond)
			if (std::count(is.beyond.begin(), is.beyond.end(), thing) < std::count(was.beyond.begin(), was.beyond.end(), thing))
				return fail("something else it carries would be lost (" + thing + ")");
		if (!(is.things == was.things)) return fail("its pictures would not stay as they are");
		if (was.has_frames && is.frames != was.frames) {
			std::string which;
			for (const std::string& frame : was.frames)
				if (which.empty() && !std::binary_search(is.frames.begin(), is.frames.end(), frame)) which = frame.substr(0, frame.find('='));
			for (const std::string& frame : is.frames)
				if (which.empty() && !std::binary_search(was.frames.begin(), was.frames.end(), frame)) which = frame.substr(0, frame.find('='));
			return fail("its other tags would not all stay as they are (the frame " + which + ")");
		}
		if (was.has_atoms && is.atoms != was.atoms) {
			std::string which;
			for (const std::string& atom : was.atoms)
				if (which.empty() && !std::binary_search(is.atoms.begin(), is.atoms.end(), atom)) which = atom.substr(0, atom.find('='));
			for (const std::string& atom : is.atoms)
				if (which.empty() && !std::binary_search(was.atoms.begin(), was.atoms.end(), atom)) which = atom.substr(0, atom.find('='));
			return fail("its other tags would not all stay as they are (the atom " + shown(which) + ")");
		}
		if (!own_flac) {
			std::vector<TagText> now;
			if (!read_tag_texts(out.copy, now, &why)) return fail(why);
			const auto pictures = was.things.find("PICTURE");
			if (const std::string lost = text_lost(texts, now, edits, my_frames, my_atoms, rating, pictures == was.things.end() ? 0 : pictures->second.size()); !lost.empty()) return fail(lost);
		}
		if (is.rate != was.rate || is.channels != was.channels || std::abs(is.ms - was.ms) > 1) return fail("the copy does not describe the same audio");
		if (own_flac && !only_comments_differ(out.file, out.copy, edits, &why)) return fail(why);
		// 3. The audio, sample for sample.
		if (!same_audio(out.file, out.copy, &why, cancelled)) return fail(why);
		// 4. On the disk, all of the above found of this very copy, and the file still the one that was copied.
		if (!work->flush()) return fail("the copy could not be brought to the disk");
		FileMark now, made;
		if (!mark_of(out.file, now) || !(now == out.seen) || (!held.empty() && sum_of(out.file) != held)) return fail("the file changed while its copy was being made");
		if (!work->mark(made) || !work->in_place()) return fail("the copy beside it is gone (is another program at work there?)");
		if (!work->leave()) return fail("the copy could not be brought to the disk");
		// (Looked at once more by its name, since some systems note a file's time as it is closed.)
		if (!mark_of(out.copy, out.made) || out.made.id != made.id || out.made.size != made.size) {
			out.copy.clear();                    // what is there now is not ours to remove
			return fail("the copy beside it is gone (is another program at work there?)");
		}
		out.ok = true;
		return out;
	} catch (const std::exception& e) {
		return fail(e.what());
	}
}

bool put_in_place(const NamesWrite& prepared, std::string* problem) {
	const auto no = [&](const std::string& why) {
		if (problem) *problem = why;
		give_up(prepared);
		return false;
	};
	if (!prepared.ok) return no(prepared.problem);
	if (prepared.same) return true;
	if (prepared.copy.empty() || prepared.file.empty() || !is_working_copy_name(prepared.copy, prepared.file)) return no("there is no copy to put in its place");
	// What is under the copy's name must be the very file that was checked.
	FileMark now;
	if (!mark_of(prepared.copy, now) || !(now == prepared.made)) {
		if (problem) *problem = "the copy that was checked is no longer there (is another program writing to this file?)";
		return false;                  // and what is there now is not ours to remove
	}
	if (!mark_of(prepared.file, now) || !(now == prepared.seen)) return no("the file changed while its copy was being made");
	std::string why;
	if (!take_place(prepared.copy, prepared.file, &why)) return no(why);
	return true;
}

void give_up(const NamesWrite& prepared) {
	// Only ever a file of the name working copies have: this is a removal.
	if (prepared.file.empty() || prepared.copy.empty() || !is_working_copy_name(prepared.copy, prepared.file)) return;
	// And only the copy that was made: another program's, under the same name, is its own. Known
	// by the whole mark, not its number alone: a file system may give a new file the number of
	// one just removed (ext4 does, at once), and did so to another program's copy in a test.
	FileMark now;
	if (prepared.made.id != 0 && mark_of(prepared.copy, now) && !(now == prepared.made)) return;
	std::error_code ec;
	fs::remove(prepared.copy, ec);
}

NamesWrite write_names(const std::string& path, const std::vector<NameChange>& changes, const std::function<bool()>& cancelled) {
	NamesWrite prepared = prepare_names(path, changes, cancelled);
	if (!prepared.ok || prepared.same) return prepared;
	std::string why;
	if (!put_in_place(prepared, &why)) {
		prepared.ok = false;
		prepared.problem = why;
		prepared.written.clear();
	}
	prepared.copy.clear();
	return prepared;
}

}  // namespace arietta
