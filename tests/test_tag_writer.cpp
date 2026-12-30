// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Names written into files: on files whose tags the tests write byte by byte (tag_test_files.h),
// so that what is checked is not what the same library wrote a moment before; and, where the
// ffmpeg program is at hand, on the kinds of file the tests cannot write themselves.
#include <gtest/gtest.h>
#include <taglib.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <tuple>
#include <vector>

#include <asffile.h>
#include <asftag.h>
#include <dsffile.h>
#include <id3v2tag.h>
#include <mp4file.h>
#include <popularimeterframe.h>
#include <tpropertymap.h>

#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif

#ifdef _WIN32
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#endif

#include "engine/source.h"
#include "engine/file_swap.h"
#include "library/flac_tags.h"
#include "library/probe.h"
#include "library/tag_writer.h"
#include "library/tags.h"
#include "tag_test_files.h"
#include "portable.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

// A folder of the test's own.
struct Folder {
	fs::path dir;
	explicit Folder(const std::string& name) {
		dir = test_files::temp_dir() / name;
		fs::remove_all(dir);
		fs::create_directories(dir);
	}
	std::string put(const std::string& name, const Bytes& data) const {
		const fs::path path = dir / name;
		std::ofstream out(path, std::ios::binary);
		out.write((const char*)data.data(), (std::streamsize)data.size());
		return path.generic_string();
	}
	// Everything in it, hidden files too.
	Names names() const {
		Names out;
		for (const fs::directory_entry& e : fs::directory_iterator(dir)) out.push_back(e.path().filename().generic_string());
		std::sort(out.begin(), out.end());
		return out;
	}
};

Bytes bytes_of(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

#ifndef _WIN32
// An Ogg file's pages with their checksums worked out anew, after bytes in them were changed.
void ogg_checksums(Bytes& f) {
	for (size_t at = 0; at + 27 <= f.size() && std::equal(f.begin() + (std::ptrdiff_t)at, f.begin() + (std::ptrdiff_t)at + 4, "OggS");) {
		size_t n = 27 + (size_t)f[at + 26];
		for (size_t s = 0; s < f[at + 26]; ++s) n += f[at + 27 + s];
		std::fill_n(f.begin() + (std::ptrdiff_t)at + 22, 4, (uint8_t)0);
		uint32_t crc = 0;
		for (size_t i = at; i < at + n && i < f.size(); ++i) {
			crc ^= (uint32_t)f[i] << 24;
			for (int b = 0; b < 8; ++b) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
		}
		for (size_t i = 0; i < 4; ++i) f[at + 22 + i] = (uint8_t)(crc >> (8 * i));
		at += n;
	}
}
#endif

Tags tags_of(const std::string& path, std::vector<Picture>* pictures = nullptr) {
	Tags t;
	std::string error;
	EXPECT_TRUE(read_tags(path, t, nullptr, pictures, &error)) << error;
	return t;
}

// Every sample the player would get from the file.
Bytes audio_of(const std::string& path) {
	TrackRef ref;
	ref.path = path;
	const std::unique_ptr<Source> source = open_source(ref);
	return test_files::read_all(*source);
}

bool holds(const Bytes& file, const std::string& text) {
	const Bytes what(text.begin(), text.end());
	return std::search(file.begin(), file.end(), what.begin(), what.end()) != file.end();
}
size_t times(const Bytes& file, const std::string& text) {
	const Bytes what(text.begin(), text.end());
	size_t n = 0;
	for (auto at = file.begin(); (at = std::search(at, file.end(), what.begin(), what.end())) != file.end(); ++at) ++n;
	return n;
}
// Plain letters as two bytes each, the lower first: how the older ID3 tag writes text that is not Western one-byte text.
std::string two_bytes(const std::string& plain) {
	std::string out;
	for (const char c : plain) {
		out.push_back(c);
		out.push_back('\0');
	}
	return out;
}

std::string other(const Tags& t, const std::string& key) {
	for (const auto& [k, v] : t.other)
		if (k == key) return v;
	return {};
}

// A text frame as ID3v2.3 has it, in the Western one-byte letters.
Bytes text3(const char* id, const std::string& value) {
	Bytes c = {0};
	c.insert(c.end(), value.begin(), value.end());
	return test_files::id3_frame(id, c, 3);
}

// The old tag at the very end of an MP3 file: 128 bytes with room for thirty letters a name.
Bytes id3v1(const std::string& title, const std::string& artist, const std::string& album) {
	Bytes t = {'T', 'A', 'G'};
	for (const std::string* s : {&title, &artist, &album}) {
		Bytes field(30, 0);
		std::copy(s->begin(), s->begin() + (long)std::min<size_t>(30, s->size()), field.begin());
		t.insert(t.end(), field.begin(), field.end());
	}
	t.insert(t.end(), {'1', '9', '9', '9'});
	t.insert(t.end(), 30, 0);
	t.push_back(255);
	return t;
}

bool ends_with_old_tag(const Bytes& file) { return file.size() >= 128 && std::equal(file.end() - 128, file.end() - 125, "TAG"); }

Bytes tone(unsigned frames, int step = 7) {
	Bytes samples(frames * 4);
	for (size_t i = 0; i < samples.size(); ++i) samples[i] = (uint8_t)(i * (size_t)step);
	return samples;
}

const Bytes kPicture = {0xFF, 0xD8, 0xFF, 0xE0, 9, 8, 7, 6, 5, 4, 3, 2, 1};

}  // namespace

// The case everything else is a variation of: a FLAC file with all a careful tagger writes.
TEST(TagWriter, NamesGoIntoAFlacFileAndNothingElseChanges) {
	const Folder folder("tw-flac");
	const std::string path = folder.put("03 - Old.flac", test_files::flac_with({
		{4, test_files::vorbis_comments({
			{"TITLE", "Old Title"}, {"TITLESORT", "Old Title"}, {"ARTIST", "Old Artist"}, {"ARTISTSORT", "Artist, Old"}, {"ALBUM", "Old Album"},
			{"ALBUMARTIST", "Old Artist"}, {"DATE", "1999"}, {"GENRE", "Rock"}, {"TRACKNUMBER", "3"}, {"TRACKTOTAL", "12"}, {"DISCNUMBER", "1/2"},
			{"COMPOSER", "Somebody"}, {"REPLAYGAIN_TRACK_GAIN", "-7.23 dB"}, {"COMMENT", "from the remaster"}, {"MOOD", "Tense"},
			{"MUSICBRAINZ_ALBUMID", "alb-1"}, {"LYRICS", "[00:01.00]a made-up line"}, {"replaygain_album_gain", "-6.50 dB"}, {"Mixed Case", "kept"},
		})},
		{6, test_files::flac_picture(3, "image/jpeg", "front", kPicture)},
		{2, {'A', 'R', 'I', 'T', 1, 2, 3, 4, 5, 250, 251}},      // a block of some program's own
	}));
	const Bytes audio = audio_of(path);
	ASSERT_GT(audio.size(), 0u);

	const NamesWrite done = write_names(path, {{"title", "New Title"}, {"artist", "First One; Second One"}, {"album", "New Album"}, {"track", "5"}, {"disc", "2"},
	                                           {"genre", "Jazz; Blues"}, {"date", "1971"}, {"composer", "Somebody"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_FALSE(done.same);
	EXPECT_EQ(done.written, (Names{"title", "artist", "album", "track", "disc", "genre", "date"}));      // not the composer: the file said that already
	EXPECT_EQ(folder.names(), (Names{"03 - Old.flac"}));                                                 // nothing is left beside it

	std::vector<Picture> pictures;
	const Tags t = tags_of(path, &pictures);
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.title_sort, "");                                // the name to sort by belonged to the old name
	EXPECT_EQ(t.artists, (Names{"First One", "Second One"}));
	EXPECT_EQ(t.artist_sort, "");
	EXPECT_EQ(t.album, "New Album");
	EXPECT_EQ(t.album_artists, (Names{"Old Artist"}));          // not asked for: as it was
	EXPECT_EQ(t.track, 5);
	EXPECT_EQ(t.track_total, 12);
	EXPECT_EQ(t.disc, 2);
	EXPECT_EQ(t.disc_total, 2);                                 // "1/2" is "2/2" now
	EXPECT_EQ(t.genres, (Names{"Jazz", "Blues"}));
	EXPECT_EQ(t.date, "1971");
	EXPECT_EQ(t.composers, (Names{"Somebody"}));
	EXPECT_TRUE(t.track_gain.known);
	EXPECT_DOUBLE_EQ(t.track_gain.db, -7.23);
	EXPECT_EQ(t.comment, "from the remaster");
	EXPECT_EQ(other(t, "MOOD"), "Tense");
	EXPECT_EQ(t.mb_album_id, "alb-1");
	EXPECT_EQ(t.lyrics, "[00:01.00]a made-up line");
	ASSERT_EQ(pictures.size(), 1u);
	EXPECT_EQ(pictures[0].data, kPicture);
	EXPECT_EQ(pictures[0].description, "front");
	EXPECT_EQ(audio_of(path), audio);
	// Several artists are several entries, as files of this kind have them.
	const Bytes now = bytes_of(path);
	EXPECT_TRUE(holds(now, "ARTIST=First One"));
	EXPECT_TRUE(holds(now, "ARTIST=Second One"));
	EXPECT_TRUE(holds(now, "DISCNUMBER=2/2"));
	// What was not asked about stands as it was written, small letters and all, and where it stood.
	EXPECT_TRUE(holds(now, "replaygain_album_gain=-6.50 dB"));
	EXPECT_TRUE(holds(now, "Mixed Case=kept"));
	const auto place = [&](const std::string& what) {
		const Bytes bytes(what.begin(), what.end());
		return std::search(now.begin(), now.end(), bytes.begin(), bytes.end()) - now.begin();
	};
	EXPECT_LT(place("TITLE=New Title"), place("ARTIST=First One"));
	EXPECT_LT(place("ARTIST=Second One"), place("ALBUM=New Album"));
	EXPECT_LT(place("COMMENT=from the remaster"), place("MOOD=Tense"));
	EXPECT_LT(place("MOOD=Tense"), place("Mixed Case=kept"));
	EXPECT_FALSE(holds(now, "TITLESORT"));
	EXPECT_TRUE(holds(now, std::string("ARIT\x01\x02\x03\x04\x05\xFA\xFB", 11)));       // what TagLib knows nothing about is carried on

	// Asked for what it says already: nothing is done, and the file is not touched.
	const auto time = fs::last_write_time(path);
	const NamesWrite again = write_names(path, {{"title", "New Title"}, {"artist", "First One;Second One"}, {"track", "5"}});
	EXPECT_TRUE(again.ok);
	EXPECT_TRUE(again.same);
	EXPECT_TRUE(again.written.empty());
	EXPECT_EQ(bytes_of(path), now);
	EXPECT_EQ(fs::last_write_time(path), time);
	EXPECT_TRUE(names_missing(path, {{"title", "New Title"}, {"album", "Another"}}) == (Names{"album"}));

	// Taken away: the file says nothing about it any more.
	const NamesWrite less = write_names(path, {{"composer", ""}, {"track", ""}, {"genre", " "}});
	ASSERT_TRUE(less.ok) << less.problem;
	const Tags fewer = tags_of(path);
	EXPECT_TRUE(fewer.composers.empty());
	EXPECT_EQ(fewer.track, 0);
	EXPECT_EQ(fewer.track_total, 12);                           // this file says how many in a tag of its own
	EXPECT_TRUE(fewer.genres.empty());
	EXPECT_EQ(fewer.title, "New Title");
	EXPECT_EQ(audio_of(path), audio);
}

// Changed by another program while its copy was made, as long as it was and with the time it had: that change was
// gone with the file.
TEST(TagWriter, AChangeThatLeavesLengthAndTimeIsSeen) {
	const Folder folder("tw-same-time");
	const std::string path = folder.put("song.flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "Old"}, {"ARTIST", "Ann"}})}}));
	const auto time = fs::last_write_time(path);
	for (const int when : {2, 3, 4}) {
		SCOPED_TRACE(when);
		int asked = 0;
		bool changed = false;
		const NamesWrite done = write_names(path, {{"title", when % 2 ? "New" : "Newer"}}, [&] {
			if (++asked != when) return false;
			std::ifstream in(path, std::ios::binary);
			std::string bytes((std::istreambuf_iterator<char>(in)), {});
			in.close();
			const size_t at = bytes.find("Ann");
			if (at == std::string::npos) return false;
			bytes.replace(at, 3, "Bea");
			std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
			out.write(bytes.data(), (std::streamsize)bytes.size());
			out.close();
			fs::last_write_time(path, time);
			return !(changed = true);
		});
		if (!changed) continue;
		EXPECT_FALSE(done.ok);
		EXPECT_EQ(tags_of(path).artist, "Bea") << "the other program's change is gone";
		EXPECT_EQ(folder.names(), (Names{"song.flac"}));
		folder.put("song.flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "Old"}, {"ARTIST", "Ann"}})}}));
		fs::last_write_time(path, time);
	}
}

// An MP3 file with the tag most of them have: its version stays, no second tag is added at the
// file's end, and what the tag carries besides names is carried on.
TEST(TagWriter, AnId3TagKeepsItsVersionAndGetsNoSecondTag) {
	const Folder folder("tw-id3v23");
	Bytes owned = {'t', 'e', 's', 't', 's', 0, 1, 2, 3, 250};
	const Bytes tag = test_files::id3_tag({text3("TIT2", "Old Title"), text3("TPE1", "Old Artist"), text3("TSOP", "Artist, Old"), text3("TALB", "Old Album"),
	                                       text3("TPE2", "Old Artist"), text3("TRCK", "3/12"), text3("TYER", "1999"), text3("TCON", "Rock"),
	                                       test_files::id3_frame("PRIV", owned, 3), test_files::id3_picture(3, "image/jpeg", "", kPicture)},
	                                      3);
	const std::string path = folder.put("old.mp3", test_files::mp3_tagged(tag));
	const Bytes audio = audio_of(path);
	ASSERT_GT(audio.size(), 0u);

	const NamesWrite done = write_names(path, {{"title", "\xC4\x8C" "e\xC5\xBEnja"}, {"artist", "First One; Second One"}, {"track", "5"}, {"genre", "Jazz; Blues"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(folder.names(), (Names{"old.mp3"}));
	const Bytes now = bytes_of(path);
	ASSERT_GT(now.size(), 10u);
	EXPECT_EQ(now[3], 3);                                       // ID3v2.3 as before
	EXPECT_FALSE(ends_with_old_tag(now));                       // and no ID3v1 tag behind the audio
	std::vector<Picture> pictures;
	const Tags t = tags_of(path, &pictures);
	EXPECT_EQ(t.title, "\xC4\x8C" "e\xC5\xBEnja");              // letters the Western one-byte set does not have
	EXPECT_EQ(t.artists, (Names{"First One", "Second One"}));
	EXPECT_TRUE(holds(now, "First One; Second One"));           // in one value: this version of the tag has room for one
	EXPECT_TRUE(holds(now, two_bytes("e")));                    // the title in two bytes a letter, as this version writes what the Western set lacks
	EXPECT_EQ(t.artist_sort, "");
	EXPECT_EQ(t.album, "Old Album");
	EXPECT_EQ(t.album_artists, (Names{"Old Artist"}));
	EXPECT_EQ(t.track, 5);
	EXPECT_EQ(t.track_total, 12);
	EXPECT_TRUE(holds(now, "5/12"));
	EXPECT_EQ(t.genres, (Names{"Jazz", "Blues"}));
	EXPECT_EQ(t.date, "1999");
	EXPECT_TRUE(holds(now, std::string(owned.begin(), owned.end())));          // a frame TagLib knows nothing about
	ASSERT_EQ(pictures.size(), 1u);
	EXPECT_EQ(pictures[0].data, kPicture);
	EXPECT_EQ(audio_of(path), audio);
}

TEST(TagWriter, TheNewerId3TagHasSeveralValuesOneByOne) {
	const Folder folder("tw-id3v24");
	const std::string path = folder.put("old.mp3", test_files::mp3_tagged(test_files::id3_tag({
		test_files::id3_text("TIT2", {"Old Title"}), test_files::id3_text("TPE1", {"Old Artist"}), test_files::id3_text("TDRC", {"1999-03-05"}),
		test_files::id3_user_text("MOOD", {"Tense"}),
	})));
	const Bytes audio = audio_of(path);
	const NamesWrite done = write_names(path, {{"artist", "First One; Second One"}, {"albumartist", "The Band"}, {"disc", "2"}});
	ASSERT_TRUE(done.ok) << done.problem;
	const Bytes now = bytes_of(path);
	EXPECT_EQ(now[3], 4);
	EXPECT_FALSE(ends_with_old_tag(now));
	const Tags t = tags_of(path);
	EXPECT_EQ(t.artists, (Names{"First One", "Second One"}));
	EXPECT_TRUE(holds(now, std::string("First One\0Second One", 20)));
	EXPECT_EQ(t.album_artists, (Names{"The Band"}));
	EXPECT_EQ(t.disc, 2);
	EXPECT_EQ(t.title, "Old Title");
	EXPECT_EQ(t.date, "1999-03-05");
	EXPECT_EQ(other(t, "MOOD"), "Tense");
	EXPECT_EQ(audio_of(path), audio);
}

// Only the frames of the names asked for are written anew. Found on a copy of a real
// file: a tag of the newer version with the year and the day in two frames of the older
// one. To TagLib's list of tags the two are one tag with two values, and handed that list back
// it made one frame of the newer kind out of them: another program then read another date,
// though nobody had asked for the date to change.
TEST(TagWriter, FramesThatWereNotAskedAboutAreNotTouched) {
	const Folder folder("tw-frames");
	const auto old_text = [](const char* id, const std::string& value) {
		Bytes c = {0};
		c.insert(c.end(), value.begin(), value.end());
		return test_files::id3_frame(id, c);
	};
	const Bytes tag = test_files::id3_tag({test_files::id3_text("TIT2", {"Old Title"}), test_files::id3_text("TPE1", {"Old Artist"}), old_text("TYER", "2024"), old_text("TDAT", "0726"),
	                                       test_files::id3_text("TPUB", {"A Label"}), test_files::id3_user_text("ARTISTS", {"Old Artist"})});
	const std::string path = folder.put("old.dsf", test_files::dsf_tagged(tag));
	const Bytes audio = audio_of(path);
	NamesWrite done = write_names(path, {{"title", "New Title"}});
	ASSERT_TRUE(done.ok) << done.problem;
	Bytes now = bytes_of(path);
	EXPECT_TRUE(holds(now, "TYER"));
	EXPECT_TRUE(holds(now, "TDAT"));
	EXPECT_TRUE(holds(now, "0726"));
	EXPECT_FALSE(holds(now, "TDRC"));
	EXPECT_TRUE(holds(now, std::string("ARTISTS\0Old Artist", 18)));
	Tags t = tags_of(path);
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.date, "2024");
	EXPECT_EQ(t.label, "A Label");
	EXPECT_EQ(audio_of(path), audio);
	// Asked about, the date is written the way this version of the tag has it, and the old frames go;
	// and the artists one by one, which a tagger wrote besides the line, go with the old artist.
	done = write_names(path, {{"date", "1984"}, {"artist", "New Artist"}});
	ASSERT_TRUE(done.ok) << done.problem;
	now = bytes_of(path);
	EXPECT_FALSE(holds(now, "TYER"));
	EXPECT_FALSE(holds(now, "TDAT"));
	EXPECT_TRUE(holds(now, "TDRC"));
	EXPECT_FALSE(holds(now, "ARTISTS"));
	t = tags_of(path);
	EXPECT_EQ(t.date, "1984");
	EXPECT_EQ(t.artists, (Names{"New Artist"}));
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.label, "A Label");
	EXPECT_EQ(audio_of(path), audio);
}

// A file with the old tag at its end as well: both say the new names. One without any tag gets
// the kind most programs and devices read, and only that.
TEST(TagWriter, OlderTagsAreKeptInStepAndNoneIsAdded) {
	const Folder folder("tw-id3v1");
	Bytes both = test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Old Title"), text3("TPE1", "Old Artist"), text3("TALB", "Old Album")}, 3));
	const Bytes old = id3v1("Old Title", "Old Artist", "Old Album");
	both.insert(both.end(), old.begin(), old.end());
	const std::string path = folder.put("both.mp3", both);
	const Bytes audio = audio_of(path);
	NamesWrite done = write_names(path, {{"title", "New Title"}, {"album", "New Album"}});
	ASSERT_TRUE(done.ok) << done.problem;
	Bytes now = bytes_of(path);
	ASSERT_TRUE(ends_with_old_tag(now));
	const std::string tail(now.end() - 128, now.end());
	EXPECT_EQ(tail.substr(3, 9), "New Title");
	EXPECT_EQ(tail.substr(33, 10), "Old Artist");
	EXPECT_EQ(tail.substr(63, 9), "New Album");
	EXPECT_EQ(tail.substr(93, 4), "1999");                      // what the old tag says besides is its own: the newer one has no year
	EXPECT_EQ(tags_of(path).title, "New Title");
	EXPECT_EQ(audio_of(path), audio);

	const std::string bare = folder.put("bare.mp3", test_files::mp3_tagged({}));
	const Bytes bare_audio = audio_of(bare);
	done = write_names(bare, {{"title", "A Title"}, {"artist", "An Artist"}, {"track", "7"}});
	ASSERT_TRUE(done.ok) << done.problem;
	now = bytes_of(bare);
	EXPECT_TRUE(std::equal(now.begin(), now.begin() + 3, "ID3"));
	EXPECT_EQ(now[3], 3);
	EXPECT_FALSE(ends_with_old_tag(now));
	const Tags t = tags_of(bare);
	EXPECT_EQ(t.title, "A Title");
	EXPECT_EQ(t.artists, (Names{"An Artist"}));
	EXPECT_EQ(t.track, 7);
	EXPECT_EQ(audio_of(bare), bare_audio);
	EXPECT_EQ(folder.names(), (Names{"bare.mp3", "both.mp3"}));
}

// An ID3v1 tag has room for a track's number and a year, whatever form they are typed in.
TEST(TagWriter, AnOldTagKeepsItsTrackAndYear) {
	const Folder folder("tw-id3v1-forms");
	Bytes both = test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Title"), text3("TRCK", "3/12"), text3("TYER", "1999")}, 3));
	Bytes old = id3v1("Title", "Artist", "Album");
	old[125] = 0;
	old[126] = 3;                                               // its track, as ID3v1.1 has it
	both.insert(both.end(), old.begin(), old.end());
	const std::string path = folder.put("both.mp3", both);
	const auto tail = [&] {
		const Bytes now = bytes_of(path);
		return Bytes(now.end() - 128, now.end());
	};
	NamesWrite done = write_names(path, {{"title", "Other"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(tail()[126], 3);
	done = write_names(path, {{"track", "4"}, {"date", "1973-05-01"}});
	ASSERT_TRUE(done.ok) << done.problem;
	const Bytes now = tail();
	EXPECT_EQ(now[126], 4);
	EXPECT_EQ(std::string(now.begin() + 93, now.begin() + 97), "1973");
	EXPECT_EQ(tags_of(path).track, 4);
}

// An old tag has 128 bytes, and only those of the names asked about change: not its comment's last two letters,
// which lie where a newer form of it has the track's number, nor what lies behind a name's end, nor a genre with
// a number nobody has a name for. A number for the track is written only where there is room for one.
TEST(TagWriter, NothingElseOfAnOldTagChanges) {
	const Folder folder("tw-id3v1-bytes");
	struct Case {
		const char* name;
		Bytes comment;                 // bytes 97 to 126
		uint8_t genre;
		bool room;                     // for a track's number
	};
	const std::string full = "1234567890123456789012345678XY", one_short = "12345678901234567890123456789";
	Bytes with_track(30, 0), nothing(30, 0), behind(30, 0);
	std::copy_n("Short", 5, with_track.begin());
	with_track[29] = 9;
	std::copy_n("Ends", 4, behind.begin());
	std::copy_n("left over", 9, behind.begin() + 8);
	const Case cases[] = {
		{"a full comment", Bytes(full.begin(), full.end()), 13, false},
		{"one letter less", [&] { Bytes b(one_short.begin(), one_short.end()); b.push_back(0); return b; }(), 13, false},
		{"a track's number", with_track, 200, true},
		{"nothing", nothing, 255, true},
		{"something behind its end", behind, 13, true},
	};
	const auto tail = [](const std::string& path) {
		const Bytes now = bytes_of(path);
		return Bytes(now.end() - std::min<ptrdiff_t>(128, (ptrdiff_t)now.size()), now.end());
	};
	const auto text_at = [&](const std::string& path, int from, int to) {
		const Bytes now = tail(path);
		return std::string(now.begin() + from, now.begin() + to);
	};
	// By itself, and beside the newer tag; and at the end of a FLAC file without comments, where nobody reads it.
	enum class Kind { Both, Alone, Flac };
	for (const Kind kind : {Kind::Both, Kind::Alone, Kind::Flac})
		for (const Case& c : cases) {
			SCOPED_TRACE(std::string(c.name) + (kind == Kind::Both ? ", beside the newer tag" : kind == Kind::Alone ? ", alone" : ", in a FLAC file"));
			Bytes old = id3v1("Title", "Artist", "Album");
			std::copy(c.comment.begin(), c.comment.end(), old.begin() + 97);
			std::copy_n("Hidden", 6, old.begin() + 63 + 10);            // behind the album's end
			old[127] = c.genre;
			Bytes file = kind == Kind::Flac   ? test_files::flac_with({}, 9000)
			             : kind == Kind::Both ? test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Title"), text3("TPE1", "Artist"), text3("TALB", "Album")}, 3))
			                                  : test_files::mp3_tagged({});
			file.insert(file.end(), old.begin(), old.end());
			const std::string path = folder.put(kind == Kind::Flac ? "a.flac" : "a.mp3", file);
			const auto expect_kept = [&](int from, int to) {
				const Bytes now = tail(path);
				ASSERT_EQ(now.size(), 128u);
				EXPECT_EQ(std::string(now.begin(), now.begin() + 3), "TAG");
				EXPECT_EQ(Bytes(now.begin() + from, now.begin() + to), Bytes(old.begin() + from, old.begin() + to)) << "bytes " << from << " to " << to;
			};
			NamesWrite done = write_names(path, {{"title", "Another"}});
			ASSERT_TRUE(done.ok) << done.problem;
			expect_kept(33, 128);
			if (kind == Kind::Flac) {
				expect_kept(0, 33);
				continue;
			}
			EXPECT_EQ(text_at(path, 3, 10), "Another");
			done = write_names(path, {{"track", "6"}});
			ASSERT_TRUE(done.ok) << done.problem;
			EXPECT_EQ(tags_of(path).track, 6);
			expect_kept(33, c.room ? 125 : 128);
			if (c.room) EXPECT_EQ(tail(path)[125], 0);
			if (c.room) EXPECT_EQ(tail(path)[126], 6);
			done = write_names(path, {{"artist", "Somebody"}, {"date", "1970"}, {"genre", "Jazz"}});
			ASSERT_TRUE(done.ok) << done.problem;
			expect_kept(63, 93);
			expect_kept(97, c.room ? 125 : 127);
			EXPECT_EQ(tail(path)[127], 8);
			EXPECT_EQ(text_at(path, 93, 97), "1970");
		}
	// One that says nothing at all is still there.
	Bytes empty(128, 0);
	std::copy_n("TAG", 3, empty.begin());
	empty[127] = 255;
	Bytes file = test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Title")}, 3));
	file.insert(file.end(), empty.begin(), empty.end());
	const std::string path = folder.put("empty.mp3", file);
	const NamesWrite done = write_names(path, {{"album", "Another"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_TRUE(ends_with_old_tag(bytes_of(path)));
	EXPECT_EQ(text_at(path, 63, 70), "Another");
}

// Two ID3v2 tags, one behind the other: what only the second says is not lost without a word.
TEST(TagWriter, ASecondId3TagBehindTheFirstIsNotLost) {
	const Folder folder("tw-two-id3");
	const Bytes first = test_files::id3_tag({text3("TIT2", "Title")}, 3), second = test_files::id3_tag({text3("TPE1", "Only Here"), text3("TALB", "This Too")}, 3);
	Bytes file = test_files::mp3_tagged(first);
	file.insert(file.begin() + (long)first.size(), second.begin(), second.end());
	const std::string path = folder.put("two.mp3", file);
	const NamesWrite done = write_names(path, {{"title", "Other"}});
	EXPECT_FALSE(done.ok);
	EXPECT_FALSE(done.problem.empty());
	EXPECT_EQ(bytes_of(path), file);
}

// DSD files carry an ID3 tag too: at the end of a DSF file, where its header points, and in a
// chunk of a DSDIFF file, which has two texts of its own besides.
TEST(TagWriter, DsdFiles) {
	const Folder folder("tw-dsd");
	const std::string dsf = folder.put("old.dsf", test_files::dsf_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"Old Title"}), test_files::id3_text("TPE1", {"Old Artist"}),
	                                                                                           test_files::id3_picture(3, "image/jpeg", "", kPicture)})));
	const Bytes dsf_audio = audio_of(dsf);
	ASSERT_GT(dsf_audio.size(), 0u);
	NamesWrite done = write_names(dsf, {{"title", "New Title"}, {"album", "New Album"}, {"artist", "One; Two"}});
	ASSERT_TRUE(done.ok) << done.problem;
	std::vector<Picture> pictures;
	Tags t = tags_of(dsf, &pictures);
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.album, "New Album");
	EXPECT_EQ(t.artists, (Names{"One", "Two"}));
	ASSERT_EQ(pictures.size(), 1u);
	EXPECT_EQ(pictures[0].data, kPicture);
	EXPECT_EQ(audio_of(dsf), dsf_audio);
	{
		// The header says how long the file is and where its tag begins: both are true of the new file.
		const Bytes now = bytes_of(dsf);
		uint64_t length = 0, tag_at = 0;
		for (int i = 7; i >= 0; --i) {
			length = length << 8 | now[12 + (size_t)i];
			tag_at = tag_at << 8 | now[20 + (size_t)i];
		}
		EXPECT_EQ(length, now.size());
		ASSERT_LT(tag_at + 3, now.size());
		EXPECT_TRUE(std::equal(now.begin() + (long)tag_at, now.begin() + (long)tag_at + 3, "ID3"));
		EXPECT_EQ(now[tag_at + 3], 4);                          // the tag was of the newer version, and is
	}

	const std::string untagged = folder.put("bare.dsf", test_files::dsf_tagged({}));
	const Bytes bare_audio = audio_of(untagged);
	done = write_names(untagged, {{"title", "A Title"}, {"artist", "An Artist"}});
	ASSERT_TRUE(done.ok) << done.problem;
	t = tags_of(untagged);
	EXPECT_EQ(t.title, "A Title");
	EXPECT_EQ(t.artists, (Names{"An Artist"}));
	EXPECT_EQ(audio_of(untagged), bare_audio);

	const std::string dff = folder.put("old.dff", test_files::dsdiff_tagged("Old Artist", "Old Title", test_files::id3_tag({test_files::id3_text("TIT2", {"Old Title"}),
	                                                                                                                        test_files::id3_text("TPE1", {"Old Artist"}),
	                                                                                                                        test_files::id3_text("TALB", {"Old Album"})})));
	const Bytes dff_audio = audio_of(dff);
	ASSERT_GT(dff_audio.size(), 0u);
	done = write_names(dff, {{"title", "New Title"}, {"date", "1984"}});
	ASSERT_TRUE(done.ok) << done.problem;
	t = tags_of(dff);
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.artists, (Names{"Old Artist"}));
	EXPECT_EQ(t.album, "Old Album");
	EXPECT_EQ(t.date, "1984");
	EXPECT_EQ(times(bytes_of(dff), "New Title"), 2u);           // in the tag and in the format's own text
	EXPECT_EQ(times(bytes_of(dff), "Old Title"), 0u);
	EXPECT_EQ(audio_of(dff), dff_audio);
	EXPECT_EQ(folder.names(), (Names{"bare.dsf", "old.dff", "old.dsf"}));
}

TEST(TagWriter, WavFiles) {
	const Folder folder("tw-wav");
	// With the list of texts recording programs write: it is kept in step, and the names it has no room for go into a tag.
	const std::string listed = folder.put("listed.wav", test_files::wav_with_info({{"INAM", "Old Title"}, {"IART", "Old Artist"}}));
	const Bytes listed_audio = audio_of(listed);
	NamesWrite done = write_names(listed, {{"title", "New Title"}, {"albumartist", "The Band"}});
	ASSERT_TRUE(done.ok) << done.problem;
	Tags t = tags_of(listed);
	EXPECT_EQ(t.title, "New Title");
	EXPECT_EQ(t.artists, (Names{"Old Artist"}));
	EXPECT_EQ(t.album_artists, (Names{"The Band"}));
	Bytes now = bytes_of(listed);
	EXPECT_TRUE(holds(now, "INAM"));
	EXPECT_EQ(times(now, "Old Title"), 0u);
	EXPECT_EQ(audio_of(listed), listed_audio);

	// Without anything: a tag, and no list.
	const std::string bare = folder.put("bare.wav", test_files::wav(2, 44100, 16, tone(3000)));
	const Bytes bare_audio = audio_of(bare);
	done = write_names(bare, {{"title", "A Title"}, {"artist", "An Artist"}, {"album", "An Album"}, {"track", "2"}});
	ASSERT_TRUE(done.ok) << done.problem;
	t = tags_of(bare);
	EXPECT_EQ(t.title, "A Title");
	EXPECT_EQ(t.album, "An Album");
	EXPECT_EQ(t.track, 2);
	now = bytes_of(bare);
	EXPECT_FALSE(holds(now, "LIST"));
	uint32_t riff = 0;
	for (int i = 3; i >= 0; --i) riff = riff << 8 | now[4 + (size_t)i];
	EXPECT_EQ((size_t)riff + 8, now.size());                    // the file's own count of its length is right
	EXPECT_EQ(audio_of(bare), bare_audio);
}

// What is not done, and that not doing it leaves no trace.
TEST(TagWriter, WhatItRefusesItLeavesExactlyAsItWas) {
	const Folder folder("tw-refuse");
	const Bytes file = test_files::flac_tagged({{"TITLE", "Old Title"}, {"ARTIST", "Old Artist"}, {"COMPOSER", "Somebody"}});
	const std::string path = folder.put("old.flac", file);
	const auto time = fs::last_write_time(path);
	const auto untouched = [&] { return bytes_of(path) == file && fs::last_write_time(path) == time && folder.names().size() == 1; };

	// A name that the library's reader would take for two when it reads the file again.
	NamesWrite done = write_names(path, {{"title", "New Title"}, {"composer", "AC/DC"}});
	EXPECT_FALSE(done.ok);
	EXPECT_NE(done.problem.find("composer"), std::string::npos) << done.problem;
	EXPECT_TRUE(done.written.empty());
	EXPECT_TRUE(untouched());
	// Not a name there is a tag for; a name of two lines.
	EXPECT_FALSE(write_names(path, {{"bitrate", "9000"}}).ok);
	EXPECT_FALSE(write_names(path, {{"title", "One\nTwo"}}).ok);
	EXPECT_TRUE(untouched());
	// Files that are something else.
	std::string why;
	EXPECT_FALSE(takes_names("/music/disc.iso", &why));
	EXPECT_NE(why.find("disc image"), std::string::npos);
	EXPECT_FALSE(takes_names("/music/album.cue"));
	EXPECT_FALSE(takes_names("/music/notes.txt"));
	EXPECT_TRUE(takes_names("/music/Song.FLAC"));
	EXPECT_FALSE(write_names((folder.dir / "not there.flac").generic_string(), {{"title", "x"}}).ok);
	// Random bytes under a music file's name.
	Bytes noise(5000);
	for (size_t i = 0; i < noise.size(); ++i) noise[i] = (uint8_t)(i * 131 + 7);
	const std::string broken = folder.put("broken.flac", noise);
	EXPECT_FALSE(write_names(broken, {{"title", "x"}}).ok);
	EXPECT_EQ(bytes_of(broken), noise);
	fs::remove(broken);
	EXPECT_TRUE(untouched());

	// A second name on the disk for the same file: that name would keep the old file.
	const std::string twin = (folder.dir / "twin.flac").generic_string();
	fs::create_hard_link(path, twin);
	done = write_names(path, {{"title", "New Title"}});
	EXPECT_FALSE(done.ok);
	EXPECT_NE(done.problem.find("second name"), std::string::npos) << done.problem;
	fs::remove(twin);
	EXPECT_TRUE(untouched());

	if (!test_system::above_protection()) {
		// Protected against writing: its owner's word. (An administrator is not held by it, so this cannot be tried as one.)
		fs::permissions(path, fs::perms::owner_read);
		done = write_names(path, {{"title", "New Title"}});
		EXPECT_FALSE(done.ok);
		EXPECT_NE(done.problem.find("protected"), std::string::npos) << done.problem;
		fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
		fs::last_write_time(path, time);
		EXPECT_TRUE(untouched());
#ifndef _WIN32
		// A folder nothing can be made in. (On Windows that is said by its access list, which
		// this test does not change; a folder's "read-only" there means nothing of the kind.)
		fs::permissions(folder.dir, fs::perms::owner_read | fs::perms::owner_exec);
		done = write_names(path, {{"title", "New Title"}});
		fs::permissions(folder.dir, fs::perms::owner_all);
		EXPECT_FALSE(done.ok);
		EXPECT_NE(done.problem.find("folder"), std::string::npos) << done.problem;
		EXPECT_TRUE(untouched());
#endif
	}
}

#ifdef _WIN32
namespace {
// What a Samba server says, asked by the very user who may write there, of a file of mode 0644 and
// its folder of 0755: writing only for the server's own account, whose number this computer's
// sign-in does not hold.
const wchar_t* const kServersFile = L"O:S-1-5-21-1-2-3-1000G:S-1-22-2-0D:P(A;;0x12019f;;;S-1-5-21-1-2-3-1000)(A;;FR;;;S-1-22-2-0)(A;;FR;;;WD)";
const wchar_t* const kServersFolder = L"O:S-1-5-21-1-2-3-1000G:S-1-22-2-0D:P(A;;FA;;;S-1-5-21-1-2-3-1000)(A;;0x1200a9;;;S-1-22-2-0)(A;;0x1200a9;;;WD)";
bool on_the_server(const wchar_t* path) { return std::wstring(path).find(L"tw-server") != std::wstring::npos; }
}  // namespace

using GetInfo = decltype(&GetNamedSecurityInfoW);
using SetInfo = decltype(&SetNamedSecurityInfoW);
extern "C" {
extern GetInfo __real___imp_GetNamedSecurityInfoW;
extern SetInfo __real___imp_SetNamedSecurityInfoW;
}
static DWORD WINAPI servers_list(LPCWSTR path, SE_OBJECT_TYPE type, SECURITY_INFORMATION what, PSID* owner, PSID* group, PACL* dacl, PACL* sacl, PSECURITY_DESCRIPTOR* out) {
	if (!on_the_server(path)) return __real___imp_GetNamedSecurityInfoW(path, type, what, owner, group, dacl, sacl, out);
	const DWORD attributes = GetFileAttributesW(path);
	if (attributes == INVALID_FILE_ATTRIBUTES) return ERROR_FILE_NOT_FOUND;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(attributes & FILE_ATTRIBUTE_DIRECTORY ? kServersFolder : kServersFile, SDDL_REVISION_1, out, nullptr)) return GetLastError();
	BOOL there = FALSE, by_default = FALSE;
	if (owner) GetSecurityDescriptorOwner(*out, owner, &by_default);
	if (group) GetSecurityDescriptorGroup(*out, group, &by_default);
	if (dacl) GetSecurityDescriptorDacl(*out, &there, dacl, &by_default);
	return ERROR_SUCCESS;
}
static DWORD WINAPI servers_own(LPWSTR path, SE_OBJECT_TYPE type, SECURITY_INFORMATION what, PSID owner, PSID group, PACL dacl, PACL sacl) {
	return on_the_server(path) ? ERROR_SUCCESS : __real___imp_SetNamedSecurityInfoW(path, type, what, owner, group, dacl, sacl);
}
extern "C" {
GetInfo __wrap___imp_GetNamedSecurityInfoW = &servers_list;
SetInfo __wrap___imp_SetNamedSecurityInfoW = &servers_own;
}

// A library on a server (Samba, a NAS): a file's access list names the server's own accounts, so by
// the list this computer may not write, and the server lets it. The system is asked then, by opening
// the file and its folder for it. Names, ratings and loudness were refused for every file there.
TEST(TagWriter, AFileOnAServerIsWrittenWhereTheServerLetsIt) {
	const Folder folder("tw-server");
	const std::string path = folder.put("old.flac", test_files::flac_tagged({{"TITLE", "Old Title"}}));
	EXPECT_TRUE(may_be_written(path));
	EXPECT_TRUE(folder_takes_files(folder.dir.generic_string()));
	NamesWrite done = write_names(path, {{"title", "New Title"}});
	EXPECT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(tags_of(path).title, "New Title");
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));            // nothing tried out was left there
	{
		// Open in another program that lets nobody write: it may be written all the same, as on this
		// computer's own disks, and what stands in the way is said when it comes to it.
		const HANDLE other = CreateFileW(fs::path(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		ASSERT_NE(other, INVALID_HANDLE_VALUE);
		EXPECT_TRUE(may_be_written(path));
		CloseHandle(other);
	}
	// Marked read-only: its owner's word, there as anywhere.
	SetFileAttributesW(fs::path(path).c_str(), FILE_ATTRIBUTE_READONLY);
	EXPECT_FALSE(may_be_written(path));
	done = write_names(path, {{"title", "Another"}});
	EXPECT_FALSE(done.ok);
	EXPECT_NE(done.problem.find("protected"), std::string::npos) << done.problem;
	SetFileAttributesW(fs::path(path).c_str(), FILE_ATTRIBUTE_NORMAL);
	EXPECT_EQ(tags_of(path).title, "New Title");
	// What is not there takes nothing.
	EXPECT_FALSE(may_be_written((folder.dir / "none.flac").generic_string()));
	EXPECT_FALSE(folder_takes_files((folder.dir / "none").generic_string()));
}
#endif

// The two steps apart, as the library does them: a copy is made and checked; it takes the
// file's place only if the file is still the one that was copied.
TEST(TagWriter, TheCopyTakesTheFilesPlaceOnlyIfTheFileIsAsItWas) {
	const Folder folder("tw-steps");
	const Bytes file = test_files::flac_tagged({{"TITLE", "Old Title"}});
	const std::string path = folder.put("old.flac", file);

	NamesWrite ready = prepare_names(path, {{"title", "New Title"}});
	ASSERT_TRUE(ready.ok) << ready.problem;
	EXPECT_TRUE(is_working_copy_name(ready.copy, path)) << ready.copy;
	EXPECT_EQ(folder.names().size(), 2u);
	EXPECT_EQ(folder.names()[0][0], '.');                       // hidden, and with the file's ending
	EXPECT_EQ(fs::path(ready.copy).extension(), ".flac");
	EXPECT_EQ(bytes_of(path), file);                            // so far the file is as it was
	EXPECT_EQ(tags_of(ready.copy).title, "New Title");
	// Thrown away instead.
	give_up(ready);
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
	EXPECT_EQ(bytes_of(path), file);

	// Another program writes to the file between the two steps: the copy is of a file that is no more.
	ready = prepare_names(path, {{"title", "New Title"}});
	ASSERT_TRUE(ready.ok) << ready.problem;
	const Bytes other_file = test_files::flac_tagged({{"TITLE", "Somebody Else's Title"}, {"ARTIST", "Somebody Else"}});
	folder.put("old.flac", other_file);
	std::string why;
	EXPECT_FALSE(put_in_place(ready, &why));
	EXPECT_NE(why.find("changed"), std::string::npos) << why;
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
	EXPECT_EQ(bytes_of(path), other_file);

	// As a helper process is asked, and as it answers.
	NamesWrite answer;
	ASSERT_TRUE(unpack(answer_question(names_question(path, {{"title", "New Title"}, {"artist", "One; Two"}})), answer));
	ASSERT_TRUE(answer.ok) << answer.problem;
	EXPECT_EQ(answer.written, (Names{"title", "artist"}));
	EXPECT_EQ(answer.file, fs::canonical(path).generic_string());
	EXPECT_TRUE(put_in_place(answer, &why)) << why;
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
	EXPECT_EQ(tags_of(path).title, "New Title");
	EXPECT_EQ(tags_of(path).artists, (Names{"One", "Two"}));
	ASSERT_TRUE(unpack(answer_question(names_question(path, {{"title", "New Title"}})), answer));
	EXPECT_TRUE(answer.ok && answer.same);
	ASSERT_TRUE(unpack(answer_question(std::string("\x03W", 2) + "nonsense"), answer));
	EXPECT_FALSE(answer.ok);
	EXPECT_FALSE(unpack("ARw2", answer));
	// The name of the copy may be the asker's, who can clear up behind a helper that broke off; but only one that a
	// copy has, and only where nothing lies.
	const std::string mine = working_copy_name(path);
	ASSERT_TRUE(unpack(answer_question(names_question(path, {{"title", "Newer Title"}}, mine)), answer));
	ASSERT_TRUE(answer.ok) << answer.problem;
	EXPECT_EQ(answer.copy, mine);
	give_up(answer);
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
	folder.put(fs::path(mine).filename().generic_string(), {1, 2, 3});
	for (const std::string& name : {mine, (folder.dir / "theirs.flac").generic_string(), path}) {
		answer = prepare_names(path, {{"title", "Newer Title"}}, {}, name);
		EXPECT_FALSE(answer.ok) << name;
	}
	EXPECT_EQ(bytes_of(mine), (Bytes{1, 2, 3}));
	fs::remove(mine);
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
	// Somebody else puts something of theirs under the copy's name between the two steps.
	const Bytes settled = bytes_of(path);
	ready = prepare_names(path, {{"title", "The First Program's Title"}});
	ASSERT_TRUE(ready.ok) << ready.problem;
	fs::remove(ready.copy);
	folder.put(fs::path(ready.copy).filename().generic_string(), Bytes(700, 0x33));          // half of something
	EXPECT_FALSE(put_in_place(ready, &why));
	EXPECT_NE(why.find("no longer there"), std::string::npos) << why;
	EXPECT_EQ(bytes_of(path), settled);                         // the file is as it was ...
	EXPECT_EQ(bytes_of(ready.copy), Bytes(700, 0x33));          // ... and the other program's copy is left to it
	give_up(ready);
	EXPECT_TRUE(fs::exists(ready.copy));
	fs::remove(ready.copy);
	// Nobody can make this remove a file that is not a working copy.
	NamesWrite forged;
	forged.ok = true;
	forged.file = path;
	forged.copy = path;
	give_up(forged);
	EXPECT_FALSE(put_in_place(forged, &why));
	EXPECT_EQ(folder.names(), (Names{"old.flac"}));
}

#ifndef _WIN32
// Somebody else at work in the same folder puts something of theirs under the working copy's name, at any moment
// of the work: a link to another recording, or another file. Nothing is written into it, whatever comes of the names.
TEST(TagWriter, WhatComesUnderTheCopysNameIsNotWrittenInto) {
	const Folder folder("tw-under-its-name"), elsewhere("tw-under-its-name-elsewhere");
	const Bytes tagged = test_files::flac_tagged({{"TITLE", "Another Song"}, {"TRACKNUMBER", "9"}}), plain = test_files::flac_with({}, 3000),
	            mp3 = test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Another Song")}, 3)), dsf = test_files::dsf_tagged(test_files::id3_tag({text3("TIT2", "Another Song")}, 3));
	const std::pair<const char*, Bytes> kinds[] = {{".flac", test_files::flac_tagged({{"TITLE", "Old"}, {"TRACKNUMBER", "1"}})}, {".flac", test_files::flac_with({}, 2500)},
	                                                {".mp3", test_files::mp3_tagged(test_files::id3_tag({text3("TIT2", "Old")}, 3))}, {".dsf", test_files::dsf_tagged(test_files::id3_tag({text3("TIT2", "Old")}, 3))}};
	const Bytes others[] = {tagged, plain, mp3, dsf};
	for (size_t k = 0; k < std::size(kinds); ++k)
		for (const bool link : {true, false})
			for (int moment = 1; moment < 20; ++moment) {
				SCOPED_TRACE(std::string(kinds[k].first) + (link ? ", a link" : ", a file") + ", moment " + std::to_string(moment));
				const std::string path = folder.put(std::string("a") + kinds[k].first, kinds[k].second), other = elsewhere.put(std::string("b") + kinds[k].first, others[k]);
				int asked = 0;
				std::string theirs;
				const auto somebody = [&] {
					if (++asked != moment) return false;
					for (const std::string& name : folder.names())
						if (name[0] == '.') theirs = (folder.dir / name).generic_string();
					if (theirs.empty()) return false;
					fs::remove(theirs);
					if (link) fs::create_symlink(other, theirs);
					else fs::copy_file(other, theirs);
					return false;
				};
				const NamesWrite done = write_names(path, {{"title", "New Title"}}, somebody);
				EXPECT_EQ(bytes_of(other), others[k]) << "the other recording was written into";
				if (theirs.empty()) {
					ASSERT_TRUE(done.ok) << done.problem;
					if (asked < moment) moment = 20;
				} else {
					EXPECT_FALSE(done.ok);
					EXPECT_EQ(bytes_of(path), kinds[k].second);
					EXPECT_EQ(fs::is_symlink(theirs), link);
					EXPECT_EQ(bytes_of(theirs), others[k]) << "what somebody put there was written into or removed";
				}
				for (const std::string& name : folder.names()) fs::remove(folder.dir / name);
			}
}

#endif

#ifndef _WIN32
// The new file is the old one to everybody else: rights, what the file system keeps beside it,
// and the name a link leads to. And whoever was reading the old file reads it to its end.
TEST(TagWriter, TheNewFileIsTheOldOneToEverybodyElse) {
	const Folder folder("tw-same");
	const Bytes file = test_files::flac_tagged({{"TITLE", "Old Title"}});
	const std::string path = folder.put("old.flac", file);
	ASSERT_EQ(::chmod(path.c_str(), 0640), 0);
#ifdef __linux__
	const bool attributes = ::setxattr(path.c_str(), "user.arietta.test", "kept", 4, 0) == 0;
#endif
	const std::string link = (folder.dir / "link.flac").generic_string();
	fs::create_symlink("old.flac", link);
	std::ifstream reader(path, std::ios::binary);
	char first[10];
	reader.read(first, sizeof first);

	const NamesWrite done = write_names(link, {{"title", "New Title"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(done.file, fs::canonical(path).generic_string());
	EXPECT_TRUE(fs::is_symlink(link));
	EXPECT_EQ(tags_of(path).title, "New Title");
	EXPECT_EQ(folder.names(), (Names{"link.flac", "old.flac"}));
	struct stat now {};
	ASSERT_EQ(::stat(path.c_str(), &now), 0);
	EXPECT_EQ(now.st_mode & 07777, 0640u);
	EXPECT_EQ(now.st_uid, ::geteuid());
#ifdef __linux__
	if (attributes) {
		char value[16] = {};
		EXPECT_EQ(::getxattr(path.c_str(), "user.arietta.test", value, sizeof value), 4);
		EXPECT_STREQ(value, "kept");
	}
#endif
	// The reader that had the file open has the old file still, whole.
	Bytes read(first, first + sizeof first);
	read.insert(read.end(), std::istreambuf_iterator<char>(reader), std::istreambuf_iterator<char>());
	EXPECT_EQ(read, file);
}
#else
// On Windows: what the file system keeps beside the file (a stream of its own, as the mark of a
// file from the internet is) comes along; a program that has the file open keeps it from being
// replaced there, and then the file stays as it was and nothing is left beside it.
TEST(TagWriter, TheNewFileIsTheOldOneToEverybodyElse) {
	const Folder folder("tw-same");
	const Bytes file = test_files::flac_tagged({{"TITLE", "Old Title"}});
	const std::string path = folder.put("old.flac", file);
	// The files in the folder (Wine keeps a file's streams as files beside it: they are not counted).
	const auto files = [&] {
		Names out;
		for (const std::string& name : folder.names())
			if (name.find(':') == std::string::npos) out.push_back(name);
		return out;
	};
	bool streams = false;
	{
		std::ofstream beside(path + ":arietta.test", std::ios::binary);
		streams = (bool)(beside << "kept");
	}
	{
		std::ifstream reader(path, std::ios::binary);
		ASSERT_TRUE(reader.good());
		const NamesWrite held = write_names(path, {{"title", "New Title"}});
		EXPECT_FALSE(held.ok);
		EXPECT_NE(held.problem.find("another program has it open"), std::string::npos) << held.problem;
		EXPECT_EQ(tags_of(path).title, "Old Title");
		EXPECT_EQ(files(), (Names{"old.flac"}));
	}
	const NamesWrite done = write_names(path, {{"title", "New Title"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(tags_of(path).title, "New Title");
	EXPECT_EQ(files(), (Names{"old.flac"}));
	if (streams) {
		std::ifstream beside(path + ":arietta.test", std::ios::binary);
		std::string kept;
		beside >> kept;
		EXPECT_EQ(kept, "kept");
	}
}
#endif

TEST(TagWriter, TwoFilesHoldTheSameAudioOrNot) {
	const Folder folder("tw-audio");
	const std::string a = folder.put("a.wav", test_files::wav(2, 44100, 16, tone(50000)));
	const std::string same = folder.put("same.flac", test_files::flac_verbatim(2, 44100, tone(50000)));
	Bytes changed = tone(50000);
	changed[4 * 44100 + 1] ^= 0x01;                             // one bit, a second in
	const std::string b = folder.put("b.wav", test_files::wav(2, 44100, 16, changed));
	const std::string shorter = folder.put("shorter.wav", test_files::wav(2, 44100, 16, tone(49999)));
	const std::string mono = folder.put("mono.wav", test_files::wav(1, 44100, 16, tone(50000)));
	const std::string a2 = folder.put("a2.wav", test_files::wav(2, 44100, 16, tone(50000)));
	std::string why;
	EXPECT_TRUE(same_audio(a, a2, &why)) << why;
	EXPECT_FALSE(same_audio(a, b, &why));
	EXPECT_NE(why.find("differs"), std::string::npos) << why;
	EXPECT_NE(why.find("about 1 seconds"), std::string::npos) << why;
	EXPECT_FALSE(same_audio(a, shorter, &why));
	EXPECT_NE(why.find("not as long"), std::string::npos) << why;
	EXPECT_FALSE(same_audio(shorter, a, &why));
	EXPECT_FALSE(same_audio(a, mono, &why));
	EXPECT_FALSE(same_audio(a, same, &why));                    // the same samples, but not the same kind of file: not what is asked here
	EXPECT_FALSE(same_audio(a, (folder.dir / "none.wav").generic_string(), &why));
	EXPECT_FALSE(same_audio(a, a2, &why, [] { return true; }));
}

// The kinds of file the tests cannot write byte by byte: made with the ffmpeg program where
// there is one, a second of noise each.
TEST(TagWriter, TheOtherKindsOfFile) {
#ifdef _WIN32
	if (std::system("ffmpeg -version > NUL 2>&1") != 0) GTEST_SKIP() << "no ffmpeg program to make the files with";
#else
	if (std::system("ffmpeg -version > /dev/null 2>&1") != 0) GTEST_SKIP() << "no ffmpeg program to make the files with";
#endif
	const Folder folder("tw-kinds");
	struct Kind {
		const char* name;
		const char* how;
	};
	const Kind kinds[] = {
		{"vorbis.ogg", "-c:a libvorbis"}, {"opus.opus", "-c:a libopus"}, {"alac.m4a", "-c:a alac"}, {"aac.m4a", "-c:a aac"},
		{"real.mp3", "-c:a libmp3lame -id3v2_version 3"}, {"wavpack.wv", "-c:a wavpack"}, {"tta.tta", "-c:a tta"}, {"aiff.aiff", "-c:a pcm_s16be"},
		{"wma.wma", "-c:a wmav2"}, {"real.flac", "-c:a flac"}, {"oggflac.oga", "-c:a flac"},
	};
	int tried = 0;
	for (const Kind& kind : kinds) {
		SCOPED_TRACE(kind.name);
		const std::string path = (folder.dir / kind.name).generic_string();
		const std::string make = "ffmpeg -v error -y -f lavfi -i anoisesrc=d=1:c=pink:a=0.1:r=44100 -ac 2 " + std::string(kind.how) +
		                         " -metadata title='Old Title' -metadata artist='Old Artist' -metadata album='Old Album' -metadata comment='kept' '" + path + "' > /dev/null 2>&1";
		if (std::system(make.c_str()) != 0 || !fs::exists(path)) continue;       // this ffmpeg cannot write the kind
		++tried;
		const std::string kept = path + ".before";
		fs::copy_file(path, kept);
		const Tags before = tags_of(path);
		const NamesWrite done = write_names(path, {{"title", "New Title"}, {"artist", "First One; Second One"}, {"album", "New Album"}, {"albumartist", "The Band"},
		                                           {"composer", "A Writer"}, {"genre", "Jazz"}, {"date", "1971"}, {"track", "5"}, {"disc", "2"}});
		ASSERT_TRUE(done.ok) << done.problem;
		const Tags t = tags_of(path);
		EXPECT_EQ(t.title, "New Title");
		EXPECT_EQ(t.artists, (Names{"First One", "Second One"}));
		EXPECT_EQ(t.album, "New Album");
		EXPECT_EQ(t.album_artists, (Names{"The Band"}));
		EXPECT_EQ(t.composers, (Names{"A Writer"}));
		EXPECT_EQ(t.genres, (Names{"Jazz"}));
		EXPECT_EQ(t.date, "1971");
		EXPECT_EQ(t.track, 5);
		EXPECT_EQ(t.disc, 2);
		EXPECT_EQ(t.comment, before.comment);
		EXPECT_EQ(t.other, before.other);
		// The file from before, kept under another name: the same audio. (A name's ending is how readers know a file.)
		const std::string old = (folder.dir / ("before-" + std::string(kind.name))).generic_string();
		fs::rename(kept, old);
		std::string why;
		EXPECT_TRUE(same_audio(old, path, &why)) << why;
		fs::remove(old);
	}
#ifdef _WIN32
	// Under Wine the ffmpeg found may be the host's, which knows nothing of Windows' paths.
	if (tried == 0) GTEST_SKIP() << "the ffmpeg program found made none of the files";
#endif
	EXPECT_GT(tried, 3);
	for (const std::string& name : folder.names()) EXPECT_NE(name[0], '.') << name;
}

namespace {

struct Popm {
	std::string email;
	int rating = 0;
	unsigned counter = 0;
	bool operator==(const Popm&) const = default;
};

std::vector<Popm> popms_of(const std::string& path) {
	std::vector<Popm> out;
	TagLib::DSF::File f(path.c_str());
	if (!f.isValid() || !f.tag()) return out;
	for (const TagLib::ID3v2::Frame* frame : f.tag()->frameList("POPM"))
		if (const auto* p = dynamic_cast<const TagLib::ID3v2::PopularimeterFrame*>(frame)) out.push_back({p->email().to8Bit(true), p->rating(), p->counter()});
	return out;
}

Bytes popm(const std::string& who, int rating, unsigned counter) {
	Bytes b(who.begin(), who.end());
	b.push_back(0);
	b.push_back((uint8_t)rating);
	for (int shift = 24; shift >= 0; shift -= 8) b.push_back((uint8_t)(counter >> shift));
	return test_files::id3_frame("POPM", b);
}

}  // namespace

namespace {

// An atom of MP4's list of names with one value, which says it is of this kind (1: UTF-8).
Bytes atom(const std::string& name, uint32_t kind, const std::string& value) {
	Bytes out;
	const auto put = [&](uint32_t v) {
		for (int shift = 24; shift >= 0; shift -= 8) out.push_back((uint8_t)(v >> shift));
	};
	put((uint32_t)value.size() + 24);
	out.insert(out.end(), name.begin(), name.end());
	put((uint32_t)value.size() + 16);
	for (const char c : std::string("data")) out.push_back((uint8_t)c);
	put(kind);
	put(0);
	out.insert(out.end(), value.begin(), value.end());
	return out;
}

// The file with these atoms behind those in its list of names (which lies behind the music).
Bytes with_atoms(Bytes file, const std::vector<Bytes>& atoms) {
	Bytes more;
	for (const Bytes& a : atoms) more.insert(more.end(), a.begin(), a.end());
	size_t from = 0, to = file.size();
	const auto number = [&](size_t at) { return (size_t)file[at] << 24 | (size_t)file[at + 1] << 16 | (size_t)file[at + 2] << 8 | (size_t)file[at + 3]; };
	for (const std::string step : {"moov", "udta", "meta", "ilst"}) {
		size_t at = from;
		while (at + 8 <= to && std::string(file.begin() + (ptrdiff_t)at + 4, file.begin() + (ptrdiff_t)at + 8) != step) at += std::max<size_t>(8, number(at));
		if (at + 8 > to) return {};
		const size_t size = number(at), grown = size + more.size();
		for (int i = 0; i < 4; ++i) file[at + (size_t)i] = (uint8_t)(grown >> (24 - 8 * i));
		from = at + (step == "meta" ? 12 : 8);
		to = at + size;
	}
	file.insert(file.begin() + (ptrdiff_t)to, more.begin(), more.end());
	return file;
}

#ifndef _WIN32
// Made with the ffmpeg program, which may be the host's under Wine. Empty: there is none.
Bytes small_m4a(const Folder& folder) {
	const std::string path = (folder.dir / "small.m4a").generic_string();
	const std::string make = "ffmpeg -nostdin -v error -y -f lavfi -i anoisesrc=d=0.3:c=pink:a=0.1:r=44100 -ac 2 -c:a alac -metadata title=Old '" + path + "' > /dev/null 2>&1";
	if (std::system(make.c_str()) != 0) return {};
	Bytes b = bytes_of(path);
	fs::remove(path);
	return b;
}
#endif

}  // namespace

// What the library that writes tags (TagLib) cannot read it gives as nothing, and writes the tag
// back without it: an artist in Windows' letters in a WAV file's list, a comment that calls itself
// UTF-8 and is not, a second tag of a kind. The copy looked right to it, and the text, which stands
// nowhere else, was gone. Such a file is left as it is, with the reason; a text that is itself
// being put right is no reason.
TEST(TagWriter, NothingItCannotReadIsLost) {
	using namespace test_files;
	const Folder folder("tw-unreadable");
	const std::string latin = "Bj\xF6rk";
	const auto text = [](const char* id, uint8_t letters, const std::string& s, unsigned version) {
		Bytes c = {letters};
		c.insert(c.end(), s.begin(), s.end());
		return id3_frame(id, c, version);
	};
	const auto comment = [](const std::string& s, unsigned version) {     // without the zero byte between its name and its words
		Bytes c = {0, 'e', 'n', 'g'};
		c.insert(c.end(), s.begin(), s.end());
		return id3_frame("COMM", c, version);
	};
	const auto ape = [](const Fields& items) {
		Bytes body, foot;
		for (const auto& [key, value] : items) {
			put_le(body, value.size(), 4);
			put_le(body, 0, 4);
			body.insert(body.end(), key.begin(), key.end());
			body.push_back(0);
			body.insert(body.end(), value.begin(), value.end());
		}
		put_text(foot, "APETAGEX");
		put_le(foot, 2000, 4);
		put_le(foot, body.size() + 32, 4);
		put_le(foot, items.size(), 4);
		Bytes all = foot;
		put_le(all, 0xA0000000u, 4);                      // the same in front, where it says that it is the front one
		put_le(foot, 0x80000000u, 4);
		put_le(all, 0, 8);
		put_le(foot, 0, 8);
		all.insert(all.end(), body.begin(), body.end());
		all.insert(all.end(), foot.begin(), foot.end());
		return all;
	};
	const auto joined = [](Bytes a, const Bytes& b) {
		a.insert(a.end(), b.begin(), b.end());
		return a;
	};
	// The name of the file, the text that must not go, what the reason names.
	std::vector<std::tuple<std::string, std::string, std::string>> files;
	const auto put = [&](const std::string& name, const Bytes& data, const std::string& must_stay, const std::string& named) {
		folder.put(name, data);
		files.emplace_back(name, must_stay, named);
	};
	put("info.wav", wav_with_info({{"INAM", "Old"}, {"IART", latin}, {"IPRD", "Debut"}}), latin, "IART");
	put("info-comment.wav", wav_with_info({{"INAM", "Old"}, {"IART", "Ann"}, {"ICMT", "Gr\xF6\xDF" "e"}}), "Gr\xF6\xDF" "e", "ICMT");
	{
		// A second list behind the first.
		Bytes two = wav_with_info({{"INAM", "Old"}});
		const Bytes other = wav_with_info({{"IART", "In the Second"}});
		const std::string mark = "LIST";
		two.insert(two.end(), std::search(other.begin(), other.end(), mark.begin(), mark.end()), other.end());
		const uint32_t riff = (uint32_t)two.size() - 8;
		for (size_t i = 0; i < 4; ++i) two[4 + i] = (uint8_t)(riff >> (8 * i));
		put("two-lists.wav", two, "In the Second", "IART");
	}
	for (const unsigned version : {3u, 4u}) {
		const std::string v = "v" + std::to_string(version);
		put(v + "-utf8.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", version), text("TPE1", 3, latin, version)}, version)), latin, "TPE1");
		put(v + "-no-mark.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", version), text("TALB", 1, std::string("D\0e\0b\0", 6), version)}, version)), std::string("D\0e\0b\0", 6), "TALB");
		put(v + "-comment.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", version), comment("No name before it", version)}, version)), "No name before it", "COMM");
		put(v + "-own.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", version), text("TXXX", 3, "Mine" + std::string(1, 0) + latin, version)}, version)), latin, "TXXX:MINE");
	}
	// Genres with a bracket, which the library that writes tags takes for numbers and leaves out; and parts of a
	// date that go nowhere without a year.
	for (const auto& [name, genre] : std::vector<std::pair<std::string, std::string>>{{"indie", "(Indie)"}, {"eighties", "(80s) Pop"}, {"twice", "((Foo)"}, {"live", "(17)(Live)"}, {"beyond", "(300)"}})
		for (const unsigned version : {3u, 4u})
			put("genre-" + name + "-v" + std::to_string(version) + ".mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", version), text("TCON", 0, genre, version)}, version)), genre, "TCON");
	put("genre-two.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", 4), text("TCON", 0, std::string("Rock\0(Indie)", 12), 4)})), "(Indie)", "TCON");
	put("days.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", 3), text("TRDA", 0, "June 4-7, 1984", 3)}, 3)), "June 4-7, 1984", "UNKNOWN/TRDA");
	put("day-alone.mp3", mp3_tagged(id3_tag({text("TIT2", 0, "Old", 3), text("TDAT", 0, "0406", 3)}, 3)), "0406", "UNKNOWN/TDAT");
	put("tag.dsf", dsf_tagged(id3_tag({text("TIT2", 0, "Old", 4), text("TPE1", 3, latin, 4)})), latin, "TPE1");
	put("tag.dff", dsdiff_tagged("", "", id3_tag({text("TIT2", 0, "Old", 4), text("TPE1", 3, latin, 4)})), latin, "TPE1");
	put("two-tags.mp3", joined(id3_tag({text("TIT2", 0, "Old", 4)}), mp3_tagged(id3_tag({text("TPE1", 0, "In the Second", 4)}))), "In the Second", "TPE1");
	put("ape.mp3", joined(mp3_tagged(id3_tag({text("TIT2", 0, "Old", 4)})), ape({{"Title", "Old"}, {"Artist", latin}})), latin, "ARTIST");
#ifndef _WIN32
	// The kinds made with the ffmpeg program: a stand-in for the artist, then the byte that is no UTF-8.
	for (const auto& [name, how, named] : std::vector<std::tuple<std::string, std::string, std::string>>{{"a.ogg", "-c:a libvorbis", "ARTIST"},
	                                                                                                     {"a.opus", "-c:a libopus", "ARTIST"},
	                                                                                                     {"a.wv", "-c:a wavpack", "ARTIST"},
	                                                                                                     {"a.m4a", "-c:a alac", "\xC2\xA9" "ART"}}) {
		const std::string path = (folder.dir / name).generic_string();
		const std::string make = "ffmpeg -nostdin -v error -y -f lavfi -i anoisesrc=d=0.5:c=pink:a=0.1:r=44100 -ac 2 " + how + " -metadata title=Old -metadata artist=BjQrk -metadata album=Debut '" + path + "' > /dev/null 2>&1";
		if (std::system(make.c_str()) != 0) continue;
		Bytes b = bytes_of(path);
		const std::string stand_in = "BjQrk";
		size_t at_all = 0;
		for (auto at = b.begin(); (at = std::search(at, b.end(), stand_in.begin(), stand_in.end())) != b.end(); ++at, ++at_all) at[2] = 0xF6;
		ASSERT_GT(at_all, 0u) << name;
		if (name == "a.ogg" || name == "a.opus") ogg_checksums(b);
		put(name, b, latin, named);
	}
	// MP4's atoms whose texts say they are of no kind, in UTF-16 or something else, and one nobody knows.
	if (const Bytes m4a = small_m4a(folder); !m4a.empty()) {
		for (const auto& [name, kind, value] : std::vector<std::tuple<std::string, uint32_t, std::string>>{
		         {"aART", 0, "The Album's Artist"}, {"cprt", 0, "Whose It Is"}, {"desc", 2, std::string("\0A\0b\0o\0u\0t", 10)}, {"ldes", 4, "A Longer Text"}, {"soar", 0, "Artist, The"}, {"catg", 0, "Talk"},
		         {"tvsh", 0, "The Show"}, {"xyzw", 0, "Nobody Knows"}, {"\xA9wrt", 0, "Who Wrote It"}})
			put("atom-" + (name[0] == '\xA9' ? "c" + name.substr(1) : name) + ".m4a", with_atoms(m4a, {atom(name, kind, value)}), value, name[0] == '\xA9' ? "\xC2" + name : name);
		put("two-genres.m4a", with_atoms(m4a, {atom("\xA9gen", 1, "Shoegaze"), atom("gnre", 0, std::string("\0\x12", 2))}), std::string("gnre"), "\xC2\xA9gen");
		put("tempo.m4a", with_atoms(m4a, {atom("tmpo", 21, std::string("\0\0\0\x78", 4))}), std::string("\0\0\0\x78", 4), "tmpo");
	}
#endif
	for (const std::vector<NameChange>& change : {std::vector<NameChange>{{"title", "New Title"}}, std::vector<NameChange>{{"track_gain", "-6.5"}, {"track_peak", "0.98"}}})
		for (const auto& [name, must_stay, named] : files) {
			SCOPED_TRACE(name + ", " + change.front().field);
			if (change.size() > 1 && (name == "tag.dsf" || name == "tag.dff")) continue;       // no loudness into DSD
			const std::string path = (folder.dir / name).generic_string();
			const Names around = folder.names();
			const Bytes before = bytes_of(path);
			ASSERT_NE(std::search(before.begin(), before.end(), (const uint8_t*)must_stay.data(), (const uint8_t*)must_stay.data() + must_stay.size()), before.end());
			const NamesWrite w = write_names(path, change);
			EXPECT_FALSE(w.ok);
			EXPECT_TRUE(bytes_of(path) == before) << "the text is gone, or the file is another";
			EXPECT_NE(w.problem.find("(" + named + ")"), std::string::npos) << w.problem;
			EXPECT_EQ(folder.names(), around) << "a copy was left behind";
		}

	// The unreadable text is the one that is put right: then nothing is lost with it.
	const std::string right = "Bj\xC3\xB6rk";
	for (const char* name : {"info.wav", "v3-utf8.mp3", "v4-utf8.mp3", "tag.dsf", "ape.mp3"}) {
		SCOPED_TRACE(name);
		const std::string path = (folder.dir / name).generic_string();
		const NamesWrite w = write_names(path, {{"artist", right}});
		EXPECT_TRUE(w.ok) << w.problem;
		EXPECT_EQ(tags_of(path).artists, (Names{right}));
		EXPECT_EQ(tags_of(path).title, "Old");
	}
}

// What says the same in another way, or lies where only a few programs put it, is no reason to refuse.
TEST(TagWriter, WhatSaysTheSameInAnotherWayIsNotLost) {
	using namespace test_files;
	const Folder folder("tw-same");
	const auto text = [](const char* id, const std::string& s, unsigned version) {
		Bytes c = {0};
		c.insert(c.end(), s.begin(), s.end());
		return id3_frame(id, c, version);
	};
	std::vector<std::pair<std::string, Bytes>> files;
	int n = 0;
	for (const unsigned version : {3u, 4u})
		for (const std::string& genre : {std::string("(17)"), std::string("17"), std::string("(17)Rock"), std::string("(4)(17)"), std::string("(255)"), std::string("(RX)"), std::string("Rock (Indie)"), std::string("Pop/Rock"), std::string("(4)Eurodisco")})
			files.emplace_back("genre" + std::to_string(++n) + ".mp3", mp3_tagged(id3_tag({text("TIT2", "Old", version), text("TCON", genre, version)}, version)));
	files.emplace_back("genres.mp3", mp3_tagged(id3_tag({text("TIT2", "Old", 4), text("TCON", std::string("17\0Pop\0Own Kind", 15), 4)})));
	files.emplace_back("date.mp3", mp3_tagged(id3_tag({text("TIT2", "Old", 3), text("TYER", "1984", 3), text("TDAT", "0406", 3), text("TIME", "2015", 3), text("TORY", "1969", 3)}, 3)));
	files.emplace_back("people.mp3", mp3_tagged(id3_tag({text("TIT2", "Old", 3), text("IPLS", std::string("Producer\0Ann\0Guitar\0Ben", 23), 3)}, 3)));
	{
		// A few bytes of something else in front of the tag.
		Bytes junk = {0, 0, 0x55, 0x12, 'x', 0, 7};
		const Bytes mp3 = mp3_tagged(id3_tag({text("TIT2", "Old", 3), text("TPE1", "Ann", 3), text("COMM", "eng" + std::string(1, 0) + "kept", 3)}, 3));
		junk.insert(junk.end(), mp3.begin(), mp3.end());
		files.emplace_back("behind.mp3", std::move(junk));
	}
#ifndef _WIN32
	if (const Bytes m4a = small_m4a(folder); !m4a.empty()) {
		// Numbers in as many bytes as each program likes, a genre by its number, a podcast's addresses as text of a kind.
		files.emplace_back("atoms.m4a", with_atoms(m4a, {atom("trkn", 0, std::string("\0\0\0\3\0\x0C\0\0", 8)), atom("disk", 0, std::string("\0\0\0\1\0\2\0\0", 8)), atom("tmpo", 21, std::string("\0\x78", 2)),
		                                                    atom("cpil", 21, std::string("\1", 1)), atom("gnre", 0, std::string("\0\x12", 2)), atom("stik", 21, std::string("\1", 1)), atom("aART", 1, "Ann"),
		                                                    atom("purl", 1, "http://example.org/feed"), atom("egid", 1, "http://example.org/1")}));
	}
#endif
	for (const auto& [name, data] : files) {
		SCOPED_TRACE(name);
		const std::string path = folder.put(name, data);
		const Tags before = tags_of(path);
		NamesWrite w = write_names(path, {{"title", "New Title"}});
		EXPECT_TRUE(w.ok) << w.problem;
		const Tags after = tags_of(path);
		EXPECT_EQ(after.title, "New Title");
		EXPECT_EQ(after.genres, before.genres);
		EXPECT_EQ(after.date, before.date);
		EXPECT_EQ(after.artists, before.artists);
		EXPECT_EQ(after.album_artists, before.album_artists);
		EXPECT_EQ(after.comment, before.comment);
		EXPECT_EQ(after.track, before.track);
		w = write_names(path, {{"track_gain", "-6.5"}});
		EXPECT_TRUE(w.ok) << w.problem;
	}
}

// The listener's rating written into a file, where other programs look for one: ID3's POPM
// (each frame there in its owner's scale, owner and play counter kept; a new one without an
// owner, as Kid3 and Strawberry write it), a TXXX FMPS_Rating that is there, and in Vorbis
// comments FMPS_RATING, or RATING and RATING:<who> in the form they have. Nothing else changes.
TEST(TagWriter, RatingsGoWhereOtherProgramsLookForThem) {
	const Folder folder("tw-ratings-write");
	using namespace test_files;
	{
		SCOPED_TRACE("ID3 without a rating");
		const std::string path = folder.put("none.dsf", dsf_tagged(id3_tag({id3_text("TIT2", {"A Title"}), id3_text("TPUB", {"A Label"})}, 3)));
		const Bytes audio = audio_of(path);
		NamesWrite done = write_names(path, {{"rating", "8"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(popms_of(path), (std::vector<Popm>{{"", 196, 0}}));
		const Tags t = tags_of(path);
		EXPECT_EQ(t.rating, 8);
		EXPECT_EQ(t.title, "A Title");
		EXPECT_EQ(t.label, "A Label");
		EXPECT_EQ(audio_of(path), audio);
		// Again: nothing to do. Taken away: the frame stays, without a rating.
		done = write_names(path, {{"rating", "8"}});
		EXPECT_TRUE(done.ok && done.same);
		done = write_names(path, {{"rating", "0"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(popms_of(path), (std::vector<Popm>{{"", 0, 0}}));
		EXPECT_EQ(tags_of(path).rating, 0);
	}
	{
		SCOPED_TRACE("ID3 with ratings of other programs");
		const std::string path = folder.put("rated.dsf", dsf_tagged(id3_tag({id3_text("TIT2", {"A Title"}), popm("Windows Media Player 9 Series", 64, 12),
		                                                                     popm("traktor@native-instruments.de", 102, 3), id3_user_text("FMPS_Rating", {"0.4"})})));
		NamesWrite done = write_names(path, {{"rating", "9"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(popms_of(path), (std::vector<Popm>{{"Windows Media Player 9 Series", 242, 12}, {"traktor@native-instruments.de", 255, 3}}));
		EXPECT_TRUE(holds(bytes_of(path), std::string("FMPS_Rating\0" "0.9", 15)));
		EXPECT_EQ(tags_of(path).rating, 9);
		done = write_names(path, {{"rating", "6"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(popms_of(path), (std::vector<Popm>{{"Windows Media Player 9 Series", 128, 12}, {"traktor@native-instruments.de", 153, 3}}));
		EXPECT_EQ(tags_of(path).rating, 6);
	}
	{
		SCOPED_TRACE("Vorbis comments");
		const std::string fresh = folder.put("fresh.flac", flac_tagged({{"TITLE", "A Title"}, {"COMMENT", "kept"}}));
		const Bytes audio = audio_of(fresh);
		NamesWrite done = write_names(fresh, {{"rating", "8"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_TRUE(holds(bytes_of(fresh), "FMPS_RATING=0.8"));
		EXPECT_EQ(tags_of(fresh).rating, 8);
		EXPECT_EQ(tags_of(fresh).comment, "kept");
		EXPECT_EQ(audio_of(fresh), audio);
		done = write_names(fresh, {{"rating", "0"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_FALSE(holds(bytes_of(fresh), "FMPS_RATING"));
		EXPECT_EQ(tags_of(fresh).rating, 0);
		// RATING in a hundred (Kid3), in stars, and Quod Libet's own: each as it was written.
		const std::string percent = folder.put("percent.flac", flac_tagged({{"RATING", "60"}}));
		ASSERT_TRUE(write_names(percent, {{"rating", "8"}}).ok);
		EXPECT_TRUE(holds(bytes_of(percent), "RATING=80"));
		EXPECT_FALSE(holds(bytes_of(percent), "FMPS_RATING"));
		const std::string stars = folder.put("stars.flac", flac_tagged({{"RATING", "3"}}));
		ASSERT_TRUE(write_names(stars, {{"rating", "9"}}).ok);
		EXPECT_TRUE(holds(bytes_of(stars), "RATING=4.5"));
		EXPECT_EQ(tags_of(stars).rating, 9);
		const std::string who = folder.put("who.flac", flac_tagged({{"RATING:quodlibet@sacredchao.net", "0.2"}}));
		const NamesWrite by_who = write_names(who, {{"rating", "10"}});
		ASSERT_TRUE(by_who.ok) << by_who.problem;
		EXPECT_TRUE(holds(bytes_of(who), "RATING:QUODLIBET@SACREDCHAO.NET=1.0"));      // names are written in capitals, which Vorbis comments ignore
		EXPECT_EQ(tags_of(who).rating, 10);
	}
}

// The loudness Arietta measured, written where other players look for it: ReplayGain's four
// tags (gains as "+1.20 dB" against -18 LUFS, peaks with six figures), in an Opus file its
// R128 gains (1/256 dB against -23 LUFS) and no peaks. An old value goes, under the spelling
// it had; nothing else changes; DSD is refused (other players make PCM of it at levels of
// their own).
TEST(TagWriter, LoudnessGoesWhereOtherPlayersLookForIt) {
	const Folder folder("tw-loudness");
	using namespace test_files;
	const std::vector<NameChange> loudness = {{"track_gain", "-6.48"}, {"track_peak", "0.987654"}, {"album_gain", "1.2"}, {"album_peak", "1.03"}};
	const auto check = [](const Tags& t) {
		EXPECT_TRUE(t.track_gain.known);
		EXPECT_NEAR(t.track_gain.db, -6.48, 1e-9);
		EXPECT_NEAR(t.track_gain.peak, 0.987654, 1e-9);
		EXPECT_TRUE(t.album_gain.known);
		EXPECT_NEAR(t.album_gain.db, 1.2, 1e-9);
		EXPECT_NEAR(t.album_gain.peak, 1.03, 1e-9);
	};
	{
		SCOPED_TRACE("Vorbis comments");
		const std::string path = folder.put("a.flac", flac_tagged({{"TITLE", "A Title"}, {"replaygain_track_gain", "-3.00 dB"}, {"COMMENT", "kept"}}));
		const Bytes audio = audio_of(path);
		NamesWrite done = write_names(path, loudness);
		ASSERT_TRUE(done.ok) << done.problem;
		const Bytes b = bytes_of(path);
		EXPECT_TRUE(holds(b, "REPLAYGAIN_TRACK_GAIN=-6.48 dB"));
		EXPECT_TRUE(holds(b, "REPLAYGAIN_TRACK_PEAK=0.987654"));
		EXPECT_TRUE(holds(b, "REPLAYGAIN_ALBUM_GAIN=+1.20 dB"));
		EXPECT_TRUE(holds(b, "REPLAYGAIN_ALBUM_PEAK=1.030000"));
		EXPECT_FALSE(holds(b, "-3.00 dB"));
		const Tags t = tags_of(path);
		check(t);
		EXPECT_EQ(t.title, "A Title");
		EXPECT_EQ(t.comment, "kept");
		EXPECT_TRUE(t.other.empty());
		EXPECT_EQ(audio_of(path), audio);
		done = write_names(path, loudness);
		EXPECT_TRUE(done.ok && done.same) << done.problem;
		EXPECT_TRUE(names_missing(path, loudness).empty());
	}
	{
		SCOPED_TRACE("ID3v2.3");
		const std::string path = folder.put("a.mp3", mp3_tagged(id3_tag({text3("TIT2", "A Title"), id3_user_text("replaygain_track_gain", {"-3.00 dB"})}, 3)));
		const Bytes audio = audio_of(path);
		const NamesWrite done = write_names(path, loudness);
		ASSERT_TRUE(done.ok) << done.problem;
		const Bytes b = bytes_of(path);
		// The frame that was there takes the value, with the name and the kind of letters it had (two bytes each).
		EXPECT_TRUE(holds(b, two_bytes("replaygain_track_gain")));
		EXPECT_TRUE(holds(b, two_bytes("-6.48 dB")));
		EXPECT_EQ(times(b, "TXXX"), 4u);
		EXPECT_TRUE(holds(b, std::string("REPLAYGAIN_ALBUM_GAIN\0+1.20 dB", 30)));
		EXPECT_FALSE(holds(b, "-3.00 dB"));
		EXPECT_FALSE(holds(b, "ID3\x04")) << "still ID3v2.3";
		check(tags_of(path));
		EXPECT_EQ(tags_of(path).title, "A Title");
		EXPECT_EQ(audio_of(path), audio);
	}
	{
		SCOPED_TRACE("DSD, and what is no number");
		const std::string path = folder.put("a.dsf", dsf_tagged(id3_tag({id3_text("TIT2", {"A Title"})}, 3)));
		const Bytes before = bytes_of(path);
		NamesWrite done = write_names(path, loudness);
		EXPECT_FALSE(done.ok);
		EXPECT_NE(done.problem.find("DSD"), std::string::npos) << done.problem;
		EXPECT_EQ(bytes_of(path), before);
		const std::string flac = folder.put("b.flac", flac_tagged({{"TITLE", "A Title"}}));
		done = write_names(flac, {{"track_gain", "loud"}});
		EXPECT_FALSE(done.ok);
		done = write_names(flac, {{"track_peak", "-1"}});
		EXPECT_FALSE(done.ok);
	}
#ifndef _WIN32
	if (std::system("ffmpeg -version > /dev/null 2>&1") != 0) GTEST_SKIP() << "the rest needs an ffmpeg program to make the files with";
	struct Kind {
		const char* name;
		const char* how;
	};
	const Kind kinds[] = {{"opus.opus", "-c:a libopus"}, {"vorbis.ogg", "-c:a libvorbis"}, {"aac.m4a", "-c:a aac"}, {"wavpack.wv", "-c:a wavpack"}, {"wma.wma", "-c:a wmav2"}};
	for (const Kind& kind : kinds) {
		SCOPED_TRACE(kind.name);
		const std::string path = (folder.dir / kind.name).generic_string();
		const std::string make = "ffmpeg -v error -y -f lavfi -i anoisesrc=d=1:c=pink:a=0.1:r=48000 -ac 2 " + std::string(kind.how) + " -metadata title='A Title' '" + path + "' > /dev/null 2>&1";
		if (std::system(make.c_str()) != 0 || !fs::exists(path)) continue;
		const NamesWrite done = write_names(path, loudness);
		// Not every TagLib has a place for these names in WMA (asked of the one in use); without it the file is refused.
		TagLib::ASF::Tag asf;
		TagLib::PropertyMap one;
		one.insert("REPLAYGAIN_TRACK_GAIN", TagLib::StringList("-1.00 dB"));
		const bool has_none = !asf.setProperties(one).isEmpty();
		if (has_none && std::string(kind.name) == "wma.wma") {
			EXPECT_FALSE(done.ok);
			EXPECT_NE(done.problem.find("no tag for that name"), std::string::npos) << done.problem;
			continue;
		}
		ASSERT_TRUE(done.ok) << done.problem;
		const Tags t = tags_of(path);
		if (std::string(kind.name) == "opus.opus") {
			const Bytes b = bytes_of(path);
			EXPECT_TRUE(holds(b, "R128_TRACK_GAIN=-2939")) << "-6.48 - 5 dB in 1/256 dB";
			EXPECT_TRUE(holds(b, "R128_ALBUM_GAIN=-973"));
			EXPECT_FALSE(holds(b, "REPLAYGAIN"));
			EXPECT_NEAR(t.track_gain.db, -6.48, 0.002);
			EXPECT_NEAR(t.album_gain.db, 1.2, 0.002);
		} else {
			check(t);
		}
		EXPECT_EQ(t.title, "A Title");
	}
#endif
}

// Ratings in the kinds of tag the tests cannot write byte by byte (MP4 and WMA): files made
// with the ffmpeg program, each rating put in with TagLib as Kid3 and Strawberry write them,
// read back by the library's reader.
TEST(Tags, RatingsInMp4AndWma) {
#ifdef _WIN32
	GTEST_SKIP() << "the files are made with the ffmpeg program, which may be the host's under Wine";
#else
	if (std::system("ffmpeg -version > /dev/null 2>&1") != 0) GTEST_SKIP() << "no ffmpeg program to make the files with";
	const Folder folder("tw-ratings");
	const auto make = [&](const std::string& name, const char* how) {
		const std::string path = (folder.dir / name).generic_string();
		const std::string command = "ffmpeg -v error -y -f lavfi -i anoisesrc=d=0.3:c=pink:a=0.1:r=44100 -ac 2 " + std::string(how) + " '" + path + "' > /dev/null 2>&1";
		return std::system(command.c_str()) == 0 && fs::exists(path) ? path : std::string();
	};
	const auto rating = [](const std::string& path) {
		Tags t;
		EXPECT_TRUE(read_tags(path, t));
		return t.rating;
	};
	int tried = 0;
	for (const auto& [atom, value, expected] : std::vector<std::tuple<std::string, std::string, int>>{
		     {"rate", "80", 8}, {"rate", "20", 2}, {"----:com.apple.iTunes:FMPS_Rating", "0.6", 6},
		     // Numbers no int holds: no rating (made into an int before they were looked at, which is
		     // undefined; seen with -fsanitize=float-cast-overflow, which GCC's "undefined" leaves out).
		     {"rate", "1e30", 0}, {"rate", "-1e30", 0}, {"rate", "nan", 0}, {"rate", "100.4", 10}}) {
		SCOPED_TRACE(atom + "=" + value);
		const std::string path = make("rated.m4a", "-c:a alac");
		if (path.empty()) break;
		++tried;
		{
			TagLib::MP4::File f(path.c_str());
			ASSERT_TRUE(f.isValid());
			f.tag()->setItem(atom, TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
			ASSERT_TRUE(f.save());
		}
		EXPECT_EQ(rating(path), expected);
	}
	for (const auto& [name, value, expected] : std::vector<std::tuple<std::string, std::string, int>>{
		     {"WM/SharedUserRating", "75", 8}, {"WM/SharedUserRating", "99", 10}, {"WM/SharedUserRating", "1", 2}, {"FMPS/Rating", "0.4", 4}}) {
		SCOPED_TRACE(name + "=" + value);
		const std::string path = make("rated.wma", "-c:a wmav2");
		if (path.empty()) break;
		++tried;
		{
			TagLib::ASF::File f(path.c_str());
			ASSERT_TRUE(f.isValid());
			if (name == "WM/SharedUserRating") f.tag()->setAttribute(name, TagLib::ASF::Attribute((unsigned int)std::stoi(value)));
			else f.tag()->setAttribute(name, TagLib::ASF::Attribute(TagLib::String(value, TagLib::String::UTF8)));
			ASSERT_TRUE(f.save());
		}
		EXPECT_EQ(rating(path), expected);
	}
	if (tried == 0) GTEST_SKIP() << "this ffmpeg makes neither kind of file";
#endif
}

// MP4 written atom by atom: the atoms of the names asked about under the names the file has for
// them, every other atom as it was, once (TagLib's list of names wrote "iTunNORM" back as
// "ITUNNORM" beside it, and a gain over "replaygain_track_gain" beside the old one). Ratings into
// MP4 and WMA where Strawberry and Kid3, and Windows, look for them.
TEST(TagWriter, Mp4AtomByAtomAndRatingsInMp4AndWma) {
#ifdef _WIN32
	GTEST_SKIP() << "the files are made with the ffmpeg program, which may be the host's under Wine";
#else
	if (std::system("ffmpeg -version > /dev/null 2>&1") != 0) GTEST_SKIP() << "no ffmpeg program to make the files with";
	const Folder folder("tw-mp4-atoms");
	const auto make = [&](const std::string& name, const char* how) {
		const std::string path = (folder.dir / name).generic_string();
		const std::string command = "ffmpeg -v error -y -f lavfi -i anoisesrc=d=0.3:c=pink:a=0.1:r=44100 -ac 2 " + std::string(how) + " '" + path + "' > /dev/null 2>&1";
		return std::system(command.c_str()) == 0 && fs::exists(path) ? path : std::string();
	};
	using Atoms = std::vector<std::pair<std::string, std::string>>;
	const auto atoms_of = [](const std::string& path) {
		TagLib::MP4::File f(path.c_str());
		Atoms out;
		for (const auto& [name, item] : f.tag()->itemMap()) out.emplace_back(name.to8Bit(false), item.toStringList().toString("|").to8Bit(true));
		return out;
	};
	int tried = 0;
	if (const std::string path = make("atoms.m4a", "-c:a alac"); !path.empty()) {
		++tried;
		{
			TagLib::MP4::File f(path.c_str());
			ASSERT_TRUE(f.isValid());
			f.tag()->setItem("\xA9nam", TagLib::StringList(TagLib::String("Old")));
			f.tag()->setItem("----:com.apple.iTunes:iTunNORM", TagLib::StringList(TagLib::String(" 00000A1B 00000B2C")));
			f.tag()->setItem("----:com.apple.iTunes:iTunSMPB", TagLib::StringList(TagLib::String(" 00000000 00000840 000001CA 0000000000003A36")));
			f.tag()->setItem("----:com.apple.iTunes:replaygain_track_gain", TagLib::StringList(TagLib::String("-3.00 dB")));
			ASSERT_TRUE(f.save());
		}
		NamesWrite done = write_names(path, {{"title", "New Title"}, {"track_gain", "-6.48"}});
		ASSERT_TRUE(done.ok) << done.problem;
		Atoms atoms = atoms_of(path);
		EXPECT_EQ(atoms, (Atoms{{"----:com.apple.iTunes:iTunNORM", " 00000A1B 00000B2C"},
		                        {"----:com.apple.iTunes:iTunSMPB", " 00000000 00000840 000001CA 0000000000003A36"},
		                        {"----:com.apple.iTunes:replaygain_track_gain", "-6.48 dB"},
		                        {"\xA9nam", "New Title"},
		                        {"\xA9too", atoms.size() > 4 ? atoms[4].second : ""}}));
		EXPECT_EQ(tags_of(path).title, "New Title");
		// A rating where it has none: Strawberry's atom, spelt as Strawberry reads it.
		done = write_names(path, {{"rating", "8"}});
		ASSERT_TRUE(done.ok) << done.problem;
		atoms = atoms_of(path);
		EXPECT_EQ(atoms.front(), (std::pair<std::string, std::string>{"----:com.apple.iTunes:FMPS_Rating", "0.8"}));
		EXPECT_EQ(tags_of(path).rating, 8);
		done = write_names(path, {{"rating", "8"}});
		EXPECT_TRUE(done.ok && done.same);
		done = write_names(path, {{"rating", "3"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(atoms_of(path).front(), (std::pair<std::string, std::string>{"----:com.apple.iTunes:FMPS_Rating", "0.3"}));
		EXPECT_EQ(atoms_of(path).size(), atoms.size());
		done = write_names(path, {{"rating", "0"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(atoms_of(path).size(), atoms.size() - 1);
		EXPECT_EQ(tags_of(path).rating, 0);
	}
	if (const std::string path = make("rate.m4a", "-c:a alac"); !path.empty()) {
		++tried;
		{
			TagLib::MP4::File f(path.c_str());
			f.tag()->setItem("rate", TagLib::StringList(TagLib::String("60")));
			ASSERT_TRUE(f.save());
		}
		// Kid3's atom where it is, and nothing added beside it.
		NamesWrite done = write_names(path, {{"rating", "9"}});
		ASSERT_TRUE(done.ok) << done.problem;
		{
			TagLib::MP4::File f(path.c_str());
			EXPECT_EQ(f.tag()->item("rate").toStringList().toString().to8Bit(), "90");
			EXPECT_FALSE(f.tag()->contains("----:com.apple.iTunes:FMPS_Rating"));
		}
		EXPECT_EQ(tags_of(path).rating, 9);
		done = write_names(path, {{"rating", "0"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_FALSE(TagLib::MP4::File(path.c_str()).tag()->contains("rate"));
	}
	const auto attribute = [](const std::string& path, const char* name) -> std::string {
		TagLib::ASF::File f(path.c_str());
		const auto& map = f.tag()->attributeListMap();
		const auto it = map.find(name);
		if (it == map.end() || it->second.isEmpty()) return "-";
		const TagLib::ASF::Attribute& a = it->second.front();
		return a.type() == TagLib::ASF::Attribute::DWordType ? "dword " + std::to_string(a.toUInt()) : a.toString().to8Bit(true);
	};
	if (const std::string path = make("rated.wma", "-c:a wmav2"); !path.empty()) {
		++tried;
		// Windows' own where it has none, which keeps whole stars only: a half goes beside it, in Strawberry's.
		NamesWrite done = write_names(path, {{"rating", "8"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(attribute(path, "WM/SharedUserRating"), "dword 75");
		EXPECT_EQ(attribute(path, "FMPS/Rating"), "-");
		EXPECT_EQ(tags_of(path).rating, 8);
		done = write_names(path, {{"rating", "9"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(attribute(path, "WM/SharedUserRating"), "dword 99");
		EXPECT_EQ(attribute(path, "FMPS/Rating"), "0.90");
		EXPECT_EQ(tags_of(path).rating, 9);
		done = write_names(path, {{"rating", "9"}});
		EXPECT_TRUE(done.ok && done.same);
		done = write_names(path, {{"rating", "7"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(attribute(path, "FMPS/Rating"), "0.70");
		EXPECT_EQ(attribute(path, "WM/SharedUserRating"), "dword 75");
		EXPECT_EQ(tags_of(path).rating, 7);
		// Rated anew in Windows, which leaves the fraction beside it as it is; and by Strawberry, which leaves Windows'.
		const auto elsewhere = [&](unsigned windows, const char* fraction) {
			TagLib::ASF::File f(path.c_str());
			if (windows > 0) f.tag()->setAttribute("WM/SharedUserRating", TagLib::ASF::Attribute(windows));
			if (fraction) f.tag()->setAttribute("FMPS/Rating", TagLib::ASF::Attribute(TagLib::String(fraction)));
			EXPECT_TRUE(f.save());
		};
		elsewhere(25, nullptr);
		EXPECT_EQ(tags_of(path).rating, 4);
		elsewhere(1, nullptr);
		EXPECT_EQ(tags_of(path).rating, 2);
		elsewhere(0, "0.6");
		EXPECT_EQ(tags_of(path).rating, 6);
		done = write_names(path, {{"rating", "8"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(tags_of(path).rating, 8);
		elsewhere(99, nullptr);
		EXPECT_EQ(tags_of(path).rating, 10);
		done = write_names(path, {{"rating", "10"}});
		EXPECT_TRUE(done.ok && done.same);
		done = write_names(path, {{"rating", "7"}});
		ASSERT_TRUE(done.ok) << done.problem;
		done = write_names(path, {{"rating", "0"}});
		ASSERT_TRUE(done.ok) << done.problem;
		EXPECT_EQ(attribute(path, "FMPS/Rating"), "-");
		EXPECT_EQ(attribute(path, "WM/SharedUserRating"), "-");
		EXPECT_EQ(tags_of(path).rating, 0);
	}
	if (tried == 0) GTEST_SKIP() << "this ffmpeg makes neither kind of file";
#endif
}

// --- Our own writing of a FLAC file's comments (flac_tags.h) ---------------------------------------

namespace {

size_t padding_of(const FlacBlocks& f) {
	size_t all = 0;
	for (const FlacBlocks::Block& b : f.blocks)
		if (b.kind == 1) all += b.content.size();
	return all;
}

FlacBlocks blocks_of(const std::string& path) {
	FlacBlocks f;
	std::string why;
	EXPECT_TRUE(read_flac_blocks(path, f, &why)) << why;
	return f;
}

}  // namespace

TEST(FlacTags, OnlyTheCommentsChangeAndTheAudioStaysWhereItIs) {
	const Folder folder("flac-own");
	const Bytes program = {'A', 'R', 'I', 'T', 1, 2, 3, 250};
	const std::string from = folder.put("a.flac", test_files::flac_with({
		{4, test_files::vorbis_comments({{"title", "old"}, {"Artist", "Somebody"}, {"comment", "x"}, {"ARTIST", "Another"}})},
		{6, test_files::flac_picture(3, "image/jpeg", "front", kPicture)},
		{2, program},
		{1, Bytes(100, 0)},
	}));
	const std::string to = (folder.dir / "b.flac").generic_string();
	const FlacBlocks was = blocks_of(from);
	ASSERT_TRUE(was.has_comments);
	EXPECT_EQ(was.vendor, "arietta tests");
	EXPECT_EQ(was.comments, (Names{"title=old", "Artist=Somebody", "comment=x", "ARTIST=Another"}));
	EXPECT_EQ(padding_of(was), 100u);
	std::string why;

	// A longer title: the room comes from the padding, and the audio is where it was.
	std::vector<FlacEdit> edits = {{"TITLE", {"A Much Longer Title Than Before"}}};
	ASSERT_TRUE(rewrite_flac_comments(from, to, edits, &why)) << why;
	FlacBlocks is = blocks_of(to);
	EXPECT_EQ(is.comments, (Names{"TITLE=A Much Longer Title Than Before", "Artist=Somebody", "comment=x", "ARTIST=Another"}));
	EXPECT_EQ(is.vendor, "arietta tests");
	EXPECT_EQ(is.audio_at, was.audio_at);
	EXPECT_EQ(fs::file_size(to), fs::file_size(from));
	EXPECT_EQ(padding_of(is), 100u - (std::string("TITLE=A Much Longer Title Than Before").size() - std::string("title=old").size()));
	EXPECT_TRUE(only_comments_differ(from, to, edits, &why)) << why;
	EXPECT_EQ(audio_of(to), audio_of(from));
	EXPECT_EQ(tags_of(to).title, "A Much Longer Title Than Before");

	// Every entry of a name, whatever its capitals, makes way for the new ones, which stand where the first stood; a new name at the end.
	edits = {{"artist", {"One", "Two"}}, {"Album", {"New"}}, {"comment", {}}};
	ASSERT_TRUE(rewrite_flac_comments(from, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(is.comments, (Names{"title=old", "ARTIST=One", "ARTIST=Two", "ALBUM=New"}));
	EXPECT_EQ(is.audio_at, was.audio_at);
	EXPECT_TRUE(only_comments_differ(from, to, edits, &why)) << why;

	// More than the padding has room for: the file grows by what is missing, the padding stays, and the audio is still the audio.
	edits = {{"TITLE", {std::string(500, 'x')}}};
	ASSERT_TRUE(rewrite_flac_comments(from, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(padding_of(is), 100u);
	EXPECT_EQ(is.audio_at, was.audio_at + 500 + 6 - 9);
	EXPECT_EQ(fs::file_size(to), fs::file_size(from) + 500 + 6 - 9);
	EXPECT_TRUE(only_comments_differ(from, to, edits, &why)) << why;
	EXPECT_EQ(audio_of(to), audio_of(from));

	// Less: the padding takes what is left over.
	edits = {{"TITLE", {}}, {"ARTIST", {}}};
	ASSERT_TRUE(rewrite_flac_comments(from, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(is.comments, (Names{"comment=x"}));
	EXPECT_EQ(is.audio_at, was.audio_at);
	EXPECT_GT(padding_of(is), 100u);
	EXPECT_TRUE(only_comments_differ(from, to, edits, &why)) << why;

	// A file without padding: what is freed becomes padding if there is room to say that it is (four bytes), else the file is that much shorter.
	const std::string tight = folder.put("tight.flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "A Long Enough Title"}, {"ARTIST", "x"}})}, {2, program}}));
	const FlacBlocks tight_was = blocks_of(tight);
	edits = {{"TITLE", {"Short"}}};
	ASSERT_TRUE(rewrite_flac_comments(tight, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(is.audio_at, tight_was.audio_at);
	EXPECT_EQ(padding_of(is), std::string("A Long Enough Title").size() - std::string("Short").size() - 4);
	EXPECT_EQ(is.blocks.back().kind, 1u);
	EXPECT_TRUE(only_comments_differ(tight, to, edits, &why)) << why;
	edits = {{"TITLE", {"A Long Enough Tit"}}};
	ASSERT_TRUE(rewrite_flac_comments(tight, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(is.audio_at, tight_was.audio_at - 2);
	EXPECT_EQ(padding_of(is), 0u);
	EXPECT_TRUE(only_comments_differ(tight, to, edits, &why)) << why;
	EXPECT_EQ(audio_of(to), audio_of(tight));

	// A tag of the kind MP3 files have, put in front by some program: it stays in front.
	Bytes fronted = test_files::id3_tag({test_files::id3_text("TIT2", {"In Front"})});
	const Bytes plain = bytes_of(from);
	fronted.insert(fronted.end(), plain.begin(), plain.end());
	const std::string with_front = folder.put("front.flac", fronted);
	edits = {{"TITLE", {"New"}}};
	ASSERT_TRUE(rewrite_flac_comments(with_front, to, edits, &why)) << why;
	is = blocks_of(to);
	EXPECT_EQ(is.front, test_files::id3_tag({test_files::id3_text("TIT2", {"In Front"})}));
	EXPECT_EQ(is.comments[0], "TITLE=New");
	EXPECT_TRUE(only_comments_differ(with_front, to, edits, &why)) << why;

	// What the check is for: it sees a changed comment, a changed block and a changed byte of audio.
	edits = {{"TITLE", {"New"}}};
	ASSERT_TRUE(rewrite_flac_comments(from, to, edits, &why)) << why;
	EXPECT_FALSE(only_comments_differ(from, to, {{"TITLE", {"Other"}}}, &why));
	EXPECT_NE(why.find("comments"), std::string::npos) << why;
	Bytes spoiled = bytes_of(to);
	spoiled.back() ^= 1;
	folder.put("spoiled.flac", spoiled);
	EXPECT_FALSE(only_comments_differ(from, (folder.dir / "spoiled.flac").generic_string(), edits, &why));
	EXPECT_NE(why.find("audio"), std::string::npos) << why;
	spoiled = bytes_of(to);
	const Bytes mark(program.begin(), program.end());
	*(std::search(spoiled.begin(), spoiled.end(), mark.begin(), mark.end()) + 5) ^= 1;
	folder.put("spoiled.flac", spoiled);
	EXPECT_FALSE(only_comments_differ(from, (folder.dir / "spoiled.flac").generic_string(), edits, &why));
	EXPECT_NE(why.find("block"), std::string::npos) << why;
	spoiled = bytes_of(to);
	spoiled.push_back(0);
	folder.put("spoiled.flac", spoiled);
	EXPECT_FALSE(only_comments_differ(from, (folder.dir / "spoiled.flac").generic_string(), edits, &why));

	// What is no FLAC file, or not one this can be done to, is refused, and nothing is written.
	fs::remove(to);
	EXPECT_FALSE(rewrite_flac_comments(folder.put("short.flac", {'f', 'L'}), to, edits, &why));
	EXPECT_FALSE(rewrite_flac_comments(folder.put("other.flac", Bytes(3000, 0x55)), to, edits, &why));
	Bytes cut = bytes_of(from);
	cut.resize(60);
	EXPECT_FALSE(rewrite_flac_comments(folder.put("cut.flac", cut), to, edits, &why));
	EXPECT_FALSE(rewrite_flac_comments(folder.put("bare.flac", test_files::flac_verbatim(2, 44100, tone(2000))), to, edits, &why));
	EXPECT_NE(why.find("no block of comments"), std::string::npos) << why;
	EXPECT_FALSE(rewrite_flac_comments(folder.put("twice.flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "a"}})}, {4, test_files::vorbis_comments({{"TITLE", "b"}})}})), to, edits, &why));
	Bytes lying = test_files::vorbis_comments({{"TITLE", "a"}});
	lying[0] = 200;                                                   // the encoder's name is said to be longer than the block
	EXPECT_FALSE(rewrite_flac_comments(folder.put("lying.flac", test_files::flac_with({{4, lying}})), to, edits, &why));
	EXPECT_FALSE(rewrite_flac_comments((folder.dir / "none.flac").generic_string(), to, edits, &why));
	EXPECT_FALSE(fs::exists(to));

	// A FLAC file without any comments gets its names all the same (by the other way, which makes the block).
	const std::string bare = (folder.dir / "bare.flac").generic_string();
	const Bytes bare_audio = audio_of(bare);
	const NamesWrite done = write_names(bare, {{"title", "A Title"}, {"artist", "One; Two"}});
	ASSERT_TRUE(done.ok) << done.problem;
	EXPECT_EQ(tags_of(bare).title, "A Title");
	EXPECT_EQ(tags_of(bare).artists, (Names{"One", "Two"}));
	EXPECT_EQ(audio_of(bare), bare_audio);
}
