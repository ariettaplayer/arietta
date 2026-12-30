// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What the listener said of a file goes with its music and with nothing else: through a tagger that writes names into it
// and calls it by them, a cue sheet beside it, another song under its name, a scan that was stopped, a disk that is away. On files
// the tests make.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <asftag.h>
#include <tpropertymap.h>
#include <tstringlist.h>
#include <tversionnumber.h>

#include "engine/encoder.h"
#include "engine/file_swap.h"
#include "library/convert.h"
#include "library/db.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/names_job.h"
#include "library/player_import.h"
#include "library/playlist_file.h"
#include "library/scanner.h"
#include "library/tag_writer.h"
#include "library/tags.h"
#include "ogg_flac.h"
#include "portable.h"
#include "tag_test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

// So many frames of a noise of its own for each seed, 16 bits.
Bytes noise(size_t frames, unsigned seed, int channels = 2) {
	std::minstd_rand r(seed * 7919 + 1);
	Bytes pcm(frames * 2 * (size_t)channels);
	for (size_t i = 0; i < pcm.size(); i += 2) {
		const auto v = (int16_t)((int)((r() >> 8) % 16001) - 8000);
		std::memcpy(pcm.data() + i, &v, 2);
	}
	return pcm;
}

using Said = std::vector<std::pair<std::string, std::string>>;

// A kind of file with music in it: made by Arietta's own encoder, by hand, or by the ffmpeg program where there is one.
struct Kind {
	std::string ending;
	double seconds;                   // enough for the kind to be looked at in places, not whole
	std::function<bool(const std::string& path, double seconds, unsigned seed)> make;
};

std::vector<Kind> kinds() {
	std::vector<Kind> out;
	for (const EncodeAs as : {EncodeAs::Flac, EncodeAs::Alac, EncodeAs::Wav, EncodeAs::Mp3, EncodeAs::Aac, EncodeAs::Opus}) {
		if (!can_encode(as)) continue;
		const bool lossy = !encode_kind(as).lossless;
		out.push_back({encode_kind(as).ending, lossy ? 15.0 : 3.0, [as](const std::string& path, double seconds, unsigned seed) {
			AudioFormat f;
			f.rate = as == EncodeAs::Opus ? 48000 : 44100, f.channels = 2, f.pcm = PcmFormat::S16, f.bits = 16;
			const Bytes pcm = noise((size_t)(seconds * f.rate), seed);
			Encoder e(path, f, {as, 0});
			e.write(pcm.data(), pcm.size());
			e.finish();
			return true;
		}});
	}
	const auto put = [](const std::string& path, const Bytes& data) {
		std::ofstream f(path, std::ios::binary);
		f.write((const char*)data.data(), (std::streamsize)data.size());
		return f.good();
	};
	out.push_back({".dsf", 1, [put](const std::string& path, double seconds, unsigned seed) { return put(path, test_files::dsf(2, noise((size_t)(seconds * 176400), seed))); }});
#ifndef _WIN32
	const auto with = [&](const std::string& ending, const std::string& how, double seconds) {
		out.push_back({ending, seconds, [how](const std::string& path, double s, unsigned seed) {
			const std::string make = "ffmpeg -nostdin -v error -y -f lavfi -i anoisesrc=d=" + std::to_string(s) + ":c=pink:a=0.3:r=44100:seed=" + std::to_string(seed) + " -ac 2 " + how + " '" + path + "' > /dev/null 2>&1";
			return std::system(make.c_str()) == 0;
		}});
	};
	with(".ogg", "-c:a libvorbis -b:a 192k", 15);
	with(".wma", "-c:a wmav2 -b:a 192k", 15);
	with(".oga", "-c:a flac", 3);
	with(".wv", "-c:a wavpack", 3);
	with(".tta", "-c:a tta", 3);
	with(".aiff", "-c:a pcm_s16be", 3);
#endif
	return out;
}

// The file made once for all that is done with copies of it: noise takes its time to encode. Empty: this kind cannot be made here.
Bytes made(const Kind& kind, unsigned seed) {
	const std::string path = (test_files::temp_dir() / ("again-made" + kind.ending)).generic_string();
	if (!kind.make(path, kind.seconds, seed)) return {};
	std::ifstream f(path, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(f), {});
}

struct Place {
	fs::path root;
	std::string file;
	Library lib;
	int64_t id;
	static std::string fresh(const std::string& name) {
		const fs::path dir = test_files::temp_dir() / ("again-" + name);
		fs::remove_all(dir);
		fs::create_directories(dir / "music");
		return (dir / "library.db").generic_string();
	}
	explicit Place(const std::string& name) : root(test_files::temp_dir() / ("again-" + name) / "music"), file(fresh(name)), lib(file) { id = lib.add_root(root.generic_string()); }
	std::string at(const std::string& inside) const { return (root / inside).generic_string(); }
	void put(const std::string& inside, const Bytes& data) {
		fs::create_directories((root / inside).parent_path());
		std::ofstream(root / inside, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
		later(inside);
	}
	void put(const std::string& inside, const std::string& text) { put(inside, Bytes(text.begin(), text.end())); }
	// Every change of a file gives it a time of its own.
	void later(const std::string& inside) {
		static int tick = 0;
		static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 20);
		fs::last_write_time(root / inside, base + std::chrono::seconds(10 * ++tick));
	}
	// What a tagger does: names into the file, and the file called by them.
	void tag(const std::string& inside, const Said& names) {
		std::vector<NameChange> changes;
		for (const auto& [field, value] : names) changes.push_back({field, value});
		const NamesWrite w = write_names(at(inside), changes);
		ASSERT_TRUE(w.ok) << inside << ": " << w.problem;
		later(inside);
	}
	void rename(const std::string& from, const std::string& to) {
		fs::create_directories((root / to).parent_path());
		fs::rename(root / from, root / to);
	}
	ScanResult scan(const std::function<bool()>& cancelled = {}) {
		ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		options.workers = 2;
		options.cancelled = cancelled;
		return arietta::scan(lib, options);
	}
	std::vector<TrackRow> tracks() { return lib.tracks_under(id, ""); }
	TrackRow track(const std::string& inside) {
		for (TrackRow& t : tracks())
			if (t.path == at(inside)) return t;
		return {};
	}
	TrackRow row(int64_t track) {
		TrackRow t;
		lib.track(track, t);
		return t;
	}
	void sign_as(int64_t track, const std::string& signature) {
		Statement s = Db(file).prepare("UPDATE files SET signature = NULLIF(?, '') WHERE id = (SELECT file FROM tracks WHERE id = ?)");
		s.bind(1, signature).bind(2, track).run();
	}
	NamesResult write(Written what = Written::Names) {
		NamesOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		options.what = what;
		return write_library_names(lib, 0, 0, options);
	}
};

std::string why(const NamesResult& r) { return r.kept.empty() ? "" : r.kept[0].second; }

// Everything the listener can say of a track.
void say_all(Place& p, int64_t track, int64_t list) {
	p.lib.set_rating(track, 9);
	p.lib.count_play(track);
	p.lib.set_track_note(track, "Ours");
	ASSERT_TRUE(p.lib.correct(track, "composer", "Cole Porter"));
	p.lib.add_to_playlist(list, {PlaylistAddition{track, {}, {}, {}, {}, 0}});
}

void expect_all(Place& p, int64_t track, int64_t list, const std::string& inside) {
	const TrackRow t = p.row(track);
	EXPECT_TRUE(t.present);
	EXPECT_EQ(t.path, p.at(inside));
	EXPECT_EQ(t.rating, 9);
	EXPECT_EQ(t.play_count, 1);
	EXPECT_EQ(t.note, "Ours");
	EXPECT_EQ(p.lib.corrections(track), (Said{{"composer", "Cole Porter"}}));
	const auto entries = p.lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 1u);
	EXPECT_TRUE(entries[0].there);
	EXPECT_EQ(entries[0].track.path, p.at(inside));
	EXPECT_EQ(p.tracks().size(), 1u);
	EXPECT_EQ(p.lib.summary().missing_files, 0);
}

}  // namespace

// The library keeps, as the time of a file, its own and what the cue sheets beside it make of it. What was put right, a rating and
// the loudness are written into a file of any kind beside a sheet, also where the library has no signature of it
// (from before there were any), and again after the sheet was changed.
TEST(KnownAgain, NamesAreWrittenBesideACueSheet) {
	for (const Kind& kind : kinds()) {
		const Bytes one = made(kind, 1), two = made(kind, 2);
		if (one.empty() || two.empty()) continue;
		for (const bool is_signed : {true, false}) {
			SCOPED_TRACE(kind.ending + (is_signed ? "" : ", no signature"));
			Place p("sheet");
			const std::string name = "a" + kind.ending;
			p.put(name, one);
			p.tag(name, {{"title", "Apple"}, {"artist", "Ann"}, {"album", "One"}});
			const auto sheet = [&](const std::string& title) { p.put("one.cue", "FILE \"" + name + "\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"" + title + "\"\n    INDEX 01 00:00:00\n"); };
			sheet("Apple");
			p.scan();
			ASSERT_EQ(p.tracks().size(), 1u);
			const int64_t track = p.tracks()[0].id;
			int rating = 6;
			for (const std::string title : is_signed ? std::vector<std::string>{"First", "Second"} : std::vector<std::string>{"First"}) {
				SCOPED_TRACE(title);
				if (!is_signed) p.sign_as(track, "");
				p.lib.set_rating(track, ++rating);
				NamesResult r = p.write(Written::Ratings);
				EXPECT_EQ(r.written, 1u) << why(r);
				if (kind.ending != ".dsf") {                       // (the gain of DSD is not written)
					p.scan();
					if (!is_signed) p.sign_as(track, "");
					p.lib.store_loudness({{track, -10.0 - rating, 0.5}}, -10.0 - rating, 0.5);
					r = p.write(Written::Loudness);
					// Not every TagLib has a place for these names in WMA (asked of the one in use); without it the file is refused.
					TagLib::PropertyMap gain;
					gain["REPLAYGAIN_TRACK_GAIN"] = TagLib::StringList("-1.00 dB");
					const bool has_none = kind.ending == ".wma" && !TagLib::ASF::Tag().setProperties(gain).isEmpty();
					EXPECT_EQ(r.written, has_none ? 0u : 1u) << why(r);
				}
				p.scan();
				if (!is_signed) p.sign_as(track, "");
				ASSERT_TRUE(p.lib.correct(track, "title", title));
				r = p.write();                                     // (before the scan that brings it to bear)
				EXPECT_EQ(r.written, 1u) << why(r);
				Tags tags;
				ASSERT_TRUE(read_tags(p.at(name), tags));
				EXPECT_EQ(tags.title, title);
				p.scan();
				EXPECT_EQ(p.row(track).title, title);
				EXPECT_EQ(p.row(track).rating, rating);
				EXPECT_EQ(p.scan().unchanged, 1u);
				sheet("Another");
				p.scan();
			}
			// Another recording under the name is another recording still, sheet or no sheet.
			ASSERT_TRUE(p.lib.correct(track, "title", "Third"));
			if (!is_signed) p.sign_as(track, "");
			p.put(name, two);
			EXPECT_EQ(p.write().written, 0u);
		}
	}
}

// A tagger puts a title right, or a number to it, or an album, and calls the file by it, in one go: all that was said of it is
// still said of it, for every kind of file, however long the names are, and in a library that has the signatures of an
// Arietta before.
TEST(KnownAgain, ATaggerThatRenamesWhatItWrites) {
	const std::string lengthy = "Apple, as it was sung on that evening (" + std::string(5000, 'a') + ")";
	const struct {
		const char* what;
		Said names;
		std::string to;
	} deeds[] = {{"title", {{"title", "Apple"}}, "Ann/One/Apple"},
	             {"long title", {{"title", lengthy}}, "Ann/One/Apple, as it was sung"},
	             {"number", {{"track", "7"}}, "Ann/One/07 Appel"},
	             {"album", {{"album", "The First One"}}, "Ann/The First One/Appel"},
	             {"everything", {{"title", "Apple"}, {"artist", "Anna"}, {"album", "Eins"}, {"track", "3"}, {"date", "1999"}}, "Anna/Eins/03 Apple"}};
	for (const Kind& kind : kinds()) {
		const Bytes one = made(kind, 1);
		if (one.empty()) continue;
		for (const int signature : {5, 4})
			for (const auto& deed : deeds) {
				if (signature == 4 && deed.names.size() == 1 && deed.names[0].first != "title") continue;
				SCOPED_TRACE(kind.ending + ", " + deed.what + ", signature " + std::to_string(signature));
				Place p("tagger");
				const std::string name = "Ann/One/Appel" + kind.ending;
				p.put(name, one);
				p.tag(name, {{"title", "Appel"}, {"artist", "Ann"}, {"album", "One"}});
				p.scan();
				ASSERT_EQ(p.tracks().size(), 1u);
				const int64_t track = p.tracks()[0].id, list = p.lib.add_playlist("Mix");
				say_all(p, track, list);
				p.scan();
				if (signature != 5) p.sign_as(track, file_signature(p.at(name), signature));
				p.tag(name, deed.names);
				p.rename(name, deed.to + kind.ending);
				const ScanResult r = p.scan();
				EXPECT_EQ(r.added, 0u);
				EXPECT_EQ(r.missing, 0u);
				expect_all(p, track, list, deed.to + kind.ending);
				if (deed.names[0].first == "title") EXPECT_EQ(p.row(track).title, deed.names[0].second);
				EXPECT_EQ(p.scan().unchanged, 1u);
			}
	}
}

// The same for an MP3 of three seconds, of which an Arietta before signed all, tags included.
TEST(KnownAgain, AShortFileIsKnownByItsMusicToo) {
	if (!can_encode(EncodeAs::Mp3)) GTEST_SKIP();
	Place p("short");
	fs::create_directories(p.root / "A");
	const auto all = kinds();
	const Kind& mp3 = *std::find_if(all.begin(), all.end(), [](const Kind& k) { return k.ending == ".mp3"; });
	mp3.make(p.at("A/x.mp3"), 3, 1);
	p.tag("A/x.mp3", {{"title", "Appel"}, {"artist", "Ann"}, {"album", "One"}});
	p.scan();
	const int64_t track = p.tracks().at(0).id, list = p.lib.add_playlist("Mix");
	say_all(p, track, list);
	p.scan();
	p.tag("A/x.mp3", {{"album", "Two"}, {"title", "Apple"}});
	p.rename("A/x.mp3", "B/Apple.mp3");
	p.scan();
	expect_all(p, track, list, "B/Apple.mp3");
}

// Files put right that say nothing of themselves, renamed before they are read again: the note that they are to be read is not
// what their time was.
TEST(KnownAgain, PutRightAndRenamedBeforeTheScan) {
	for (const int signature : {5, 4, 0}) {
		SCOPED_TRACE(signature);
		Place p("untagged");
		p.put("one.wav", test_files::wav(1, 8000, 16, noise(16000, 1, 1)));
		p.scan();
		const int64_t track = p.tracks().at(0).id;
		p.lib.set_rating(track, 9);
		if (signature != 5) p.sign_as(track, signature ? file_signature(p.at("one.wav"), signature) : "");
		ASSERT_TRUE(p.lib.correct(track, "title", "Apple"));
		p.rename("one.wav", "two.wav");
		if (signature == 0) {
			// (Without a signature a file is known by its time and its folder, whatever is to be done with it.)
			p.rename("two.wav", "new/one.wav");
		}
		EXPECT_EQ(p.scan().added, 0u);
		EXPECT_EQ(p.row(track).rating, 9);
		EXPECT_TRUE(p.row(track).present);
		EXPECT_EQ(p.row(track).title, "Apple");
		EXPECT_EQ(p.scan().unchanged, 1u);
	}
}

// Files that say nothing of themselves get names, and the sheet beside them is changed to name them, or taken away.
TEST(KnownAgain, FilesRenamedTogetherWithTheirSheet) {
	for (const std::string how : {"named anew", "taken away", "as it was"}) {
		SCOPED_TRACE(how);
		Place p("sheet-renamed");
		const auto sheet = [&](const std::vector<std::string>& names) {
			std::string text;
			for (size_t i = 0; i < names.size(); ++i) text += "FILE \"" + names[i] + "\" WAVE\n  TRACK 0" + std::to_string(i + 1) + " AUDIO\n    TITLE \"" + names[i] + "\"\n    INDEX 01 00:00:00\n";
			p.put("album.cue", text);
		};
		const std::vector<std::string> before = {"Track01.wav", "Track02.wav", "Track03.wav"}, after = {"01 Apple.wav", "02 Berry.wav", "03 Cherry.wav"};
		for (unsigned i = 0; i < 3; ++i) p.put(before[i], test_files::wav(1, 8000, 16, noise(16000 + i, i + 1, 1)));
		sheet(before);
		p.scan();
		std::vector<int64_t> tracks;
		for (unsigned i = 0; i < 3; ++i) {
			tracks.push_back(p.track(before[i]).id);
			p.lib.set_rating(tracks.back(), (int)i + 7);
			p.rename(before[i], after[i]);
		}
		if (how == "named anew") sheet(after);
		if (how == "taken away") fs::remove(p.root / "album.cue");
		p.scan();
		for (unsigned i = 0; i < 3; ++i) {
			EXPECT_EQ(p.row(tracks[i]).path, p.at(after[i]));
			EXPECT_EQ(p.row(tracks[i]).rating, (int)i + 7);
			EXPECT_TRUE(p.row(tracks[i]).present);
		}
		EXPECT_EQ(p.tracks().size(), 3u);
	}
}

namespace {

Bytes tagged(const std::string& title, const std::string& artist, double seconds, unsigned sound, const std::string& album = "Album") {
	Said names = {{"ALBUM", album}, {"ALBUMARTIST", "Various"}};
	if (!title.empty()) names.emplace_back("TITLE", title);
	if (!artist.empty()) names.emplace_back("ARTIST", artist);
	return test_files::flac_tagged(names, sound, (unsigned)(seconds * 44100));
}

}  // namespace

// Another song under a known name (a recorder that begins at 001 again): signature, title, artist and length all say it, so
// it is a file of its own. What lay there is gone with all that was said of it, and has it again when it is back.
TEST(KnownAgain, AnotherSongUnderAKnownName) {
	for (const bool scanned_between : {false, true}) {
		SCOPED_TRACE(scanned_between);
		Place p("another");
		p.put("REC001.flac", tagged("Apple", "Ann", 20, 1));
		p.scan();
		const int64_t apple = p.tracks().at(0).id, list = p.lib.add_playlist("Mix");
		p.lib.set_rating(apple, 9);
		p.lib.count_play(apple);
		ASSERT_TRUE(p.lib.correct(apple, "title", "Apfel"));
		p.lib.add_to_playlist(list, {PlaylistAddition{apple, {}, {}, {}, {}, 0}});
		p.scan();
		const Bytes was = tagged("Apple", "Ann", 20, 1);
		fs::remove(p.root / "REC001.flac");
		if (scanned_between) p.scan();
		p.put("REC001.flac", tagged("Berry", "Bob", 3, 2));
		p.scan();
		p.scan();
		ASSERT_EQ(p.tracks().size(), 1u);
		const TrackRow berry = p.tracks()[0];
		EXPECT_NE(berry.id, apple);
		EXPECT_EQ(berry.title, "Berry");
		EXPECT_EQ(berry.rating, 0);
		EXPECT_EQ(berry.play_count, 0);
		EXPECT_TRUE(p.lib.corrections(berry.id).empty());
		EXPECT_FALSE(p.row(apple).present);
		EXPECT_EQ(p.lib.summary().missing_files, 1);
		// The playlist goes on showing the song and where it was, not the library's own place for it.
		auto entries = p.lib.playlist_entries(list);
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_FALSE(entries[0].there);
		EXPECT_EQ(entries[0].track.path, p.at("REC001.flac"));
		EXPECT_EQ(p.write().written, 0u);
		Tags tags;
		ASSERT_TRUE(read_tags(p.at("REC001.flac"), tags));
		EXPECT_EQ(tags.title, "Berry");
		// Back, under another name.
		p.put("Apple.flac", was);
		p.scan();
		EXPECT_EQ(p.row(apple).path, p.at("Apple.flac"));
		EXPECT_TRUE(p.row(apple).present);
		EXPECT_EQ(p.row(apple).rating, 9);
		EXPECT_EQ(p.row(apple).title, "Apfel");
		entries = p.lib.playlist_entries(list);
		EXPECT_TRUE(entries.at(0).there);
		EXPECT_EQ(p.row(berry.id).title, "Berry");
		EXPECT_EQ(p.tracks().size(), 2u);
	}
}

// Another recording of the same name and length under another file name goes on as the song it was; but what was put right was said
// of the recording that went, and is not written into this one, whether it came after that had gone or before.
TEST(KnownAgain, AnotherRecordingUnderAnotherNameIsNotWrittenInto) {
	for (const bool there_before : {false, true}) {
		SCOPED_TRACE(there_before);
		Place p("another-name");
		const auto song = [&](const char* name, unsigned seed) {
			for (const Kind& kind : kinds())
				if (kind.ending == ".flac") p.put(name, made(kind, seed));
			p.tag(name, {{"title", "Apple"}, {"artist", "Ann"}, {"album", "One"}});
		};
		song("a.flac", 1);
		p.scan();
		const int64_t track = p.tracks().at(0).id;
		p.lib.set_rating(track, 9);
		ASSERT_TRUE(p.lib.correct(track, "composer", "Cole Porter"));
		p.scan();
		if (there_before) song("b.flac", 2), p.scan();
		fs::remove(p.root / "a.flac");
		if (!there_before) song("b.flac", 2);
		p.scan();
		EXPECT_EQ(p.track("b.flac").rating, 9);
		p.write();
		Tags tags;
		ASSERT_TRUE(read_tags(p.at("b.flac"), tags));
		EXPECT_TRUE(tags.composers.empty());
	}
}

// Another song of the same artist lies where the one another player knew was: what that player says stays with the one that went.
TEST(KnownAgain, AnotherPlayersRecordMeansTheSongThatWent) {
	Place p("record");
	p.put("a.flac", tagged("Part 1", "Ann", 2, 1));
	p.scan();
	const int64_t first = p.tracks().at(0).id;
	fs::remove(p.root / "a.flac");
	p.scan();
	p.put("a.flac", tagged("Part 2", "Ann", 20, 2));
	p.scan();
	const int64_t second = p.track("a.flac").id;
	ASSERT_NE(first, second);
	PlayerRecord record;
	record.kind = "test", record.name = "Test Player";
	ImportedTrack t;
	t.path = p.at("a.flac"), t.title = "Part 1", t.artist = "Ann", t.rating = 9, t.plays = 27;
	record.tracks = {t};
	EXPECT_EQ(p.lib.import_player(record, true).matched, 1);
	EXPECT_EQ(p.row(second).play_count, 0);
	EXPECT_EQ(p.row(second).rating, 0);
	EXPECT_EQ(p.row(first).play_count, 27);
}

// A playlist written where nothing was, and another program puts a file there meanwhile.
TEST(KnownAgain, APlaylistIsNotWrittenOverWhatCameMeanwhile) {
	Place p("export");
	p.put("a.flac", tagged("Apple", "Ann", 2, 1));
	p.scan();
	const int64_t list = p.lib.add_playlist("Mix");
	p.lib.add_to_playlist(list, {PlaylistAddition{p.tracks().at(0).id, {}, {}, {}, {}, 0}});
	const std::string file = (p.root / "../Mix.m3u8").generic_string();
	std::string error;
	watch_file_steps([&](const char* step, const std::string&) {
		if (std::string(step) == "make") std::ofstream(file) << "somebody's";
		return 0;
	});
	const bool written = export_playlist(p.lib, list, file, &error);
	watch_file_steps({});
	EXPECT_FALSE(written);
	EXPECT_NE(error.find("left as it is"), std::string::npos) << error;
	std::ifstream in(file);
	EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), "somebody's");
	in.close();
	fs::remove(file);
	EXPECT_TRUE(export_playlist(p.lib, list, file, &error)) << error;
	EXPECT_TRUE(export_playlist(p.lib, list, file, &error)) << error;       // (over a playlist it is written)
}

// Gone for long, and a new file that cannot be opened, which may be it: nothing is forgotten until it can.
TEST(KnownAgain, NothingIsForgottenWhileAFileCannotBeOpened) {
#ifndef _WIN32
	if (::geteuid() == 0) GTEST_SKIP() << "root may open everything";
#else
	GTEST_SKIP() << "permissions are otherwise there";
#endif
	Place p("shut-out");
	p.put("a.flac", tagged("Apple", "Ann", 20, 1));
	p.put("z.flac", tagged("Other", "Zed", 30, 5));
	p.scan();
	const int64_t track = p.track("a.flac").id;
	p.lib.set_track_note(track, "Ours");
	fs::rename(p.root / "a.flac", p.root / "../away.flac");
	p.scan();
	Db(p.file).prepare("UPDATE files SET missing_since = missing_since - 40 * 86400 WHERE missing_since IS NOT NULL").run();
	fs::rename(p.root / "../away.flac", p.root / "b.flac");
	p.tag("b.flac", {{"title", "Apple, now with a much longer name"}});
	fs::permissions(p.root / "b.flac", fs::perms::none);
	p.scan();
	p.scan();
	EXPECT_EQ(p.row(track).note, "Ours");
	fs::permissions(p.root / "b.flac", fs::perms::owner_read | fs::perms::owner_write);
	p.later("b.flac");
	p.scan();
	EXPECT_EQ(p.track("b.flac").note, "Ours");
}

// A better file of the same song goes on with everything, and so does whatever may be one: only title or artist other, spelt
// in another way, about as long, or saying nothing of itself. What was put right is shown, but it was said of another
// recording: it is not written into this one until it is said again.
TEST(KnownAgain, ABetterFileOfTheSameSong) {
	const struct {
		const char* what;
		std::string title, artist;
		double seconds;
	} files[] = {{"the same, longer by a bonus", "Apple", "Ann", 45},
	             {"spelt otherwise", "Apple (Remastered 2011)", "Ann", 45},
	             {"a letter", "Aple", "Ann", 45},
	             {"another title, as long", "Berry", "Bob", 21},
	             {"no title", "", "Bob", 45},
	             {"no artist", "Berry", "", 45}};
	for (const auto& file : files) {
		SCOPED_TRACE(file.what);
		Place p("better");
		p.put("01.flac", tagged("Apple", "Ann", 20, 1));
		p.scan();
		const int64_t track = p.tracks().at(0).id;
		p.lib.set_rating(track, 9);
		ASSERT_TRUE(p.lib.correct(track, "composer", "Cole Porter"));
		p.scan();
		p.put("01.flac", tagged(file.title, file.artist, file.seconds, 2));
		EXPECT_EQ(p.scan().changed, 1u);
		ASSERT_EQ(p.tracks().size(), 1u);
		EXPECT_EQ(p.tracks()[0].id, track);
		EXPECT_EQ(p.row(track).rating, 9);
		EXPECT_EQ(p.lib.corrections(track), (Said{{"composer", "Cole Porter"}}));
		EXPECT_EQ(names_plan(p.lib).written, 0u);
		NamesResult r = p.write();
		EXPECT_EQ(r.written, 0u);
		ASSERT_EQ(r.kept.size(), 1u);
		EXPECT_NE(r.kept[0].second.find("composer"), std::string::npos) << r.kept[0].second;
		Tags tags;
		ASSERT_TRUE(read_tags(p.at("01.flac"), tags));
		EXPECT_TRUE(tags.composers.empty());
		// What is said of this one is written; and so is the other once it is said again.
		ASSERT_TRUE(p.lib.correct(track, "genre", "Folk"));
		p.scan();
		r = p.write();
		EXPECT_EQ(r.written, 1u) << why(r);
		p.scan();
		EXPECT_EQ(p.lib.corrections(track), (Said{{"composer", "Cole Porter"}}));
		ASSERT_TRUE(p.lib.correct(track, "composer", "Cole Porter"));
		p.scan();
		r = p.write();
		EXPECT_EQ(r.written, 1u) << why(r);
		ASSERT_TRUE(read_tags(p.at("01.flac"), tags));
		EXPECT_EQ(tags.composers, std::vector<std::string>{"Cole Porter"});
		EXPECT_EQ(tags.genres, std::vector<std::string>{"Folk"});
		p.scan();
		EXPECT_TRUE(p.lib.corrections(track).empty());
	}
}

// Music copied elsewhere, a rating written into the originals afterwards, the originals deleted: the copy's file does not say it,
// and it is the listener's all the same.
TEST(KnownAgain, ARatingWrittenIntoTheOriginalOfACopy) {
	for (const int copy_says : {0, 4}) {
		SCOPED_TRACE(copy_says);
		Place p("copied");
		p.put("A/01.flac", tagged("Apple", "Ann", 1, 1));
		if (copy_says) p.tag("A/01.flac", {{"rating", std::to_string(copy_says)}});
		p.scan();
		const int64_t first = p.tracks().at(0).id;
		fs::create_directories(p.root / "B");
		fs::copy_file(p.root / "A/01.flac", p.root / "B/01.flac");
		fs::last_write_time(p.root / "B/01.flac", fs::last_write_time(p.root / "A/01.flac"));
		p.scan();
		p.lib.set_rating(first, 9);
		p.lib.count_play(first);
		ASSERT_EQ(p.write(Written::Ratings).written, 1u);
		p.scan();
		fs::remove_all(p.root / "A");
		p.scan();
		ASSERT_EQ(p.tracks().size(), 1u);
		EXPECT_EQ(p.tracks()[0].path, p.at("B/01.flac"));
		EXPECT_EQ(p.tracks()[0].rating, 9);
		EXPECT_EQ(p.tracks()[0].play_count, 1);
	}
}

// Two files of one size and time that change names, of which one was still to be read again: each has its own.
TEST(KnownAgain, ToBeReadAgainAndAtEachOthersPlace) {
	for (const bool again : {false, true}) {
		SCOPED_TRACE(again);
		Place p("swapped");
		p.put("1.flac", tagged("Apple", "Ann", 1, 1));
		p.put("2.flac", tagged("Berry", "Ann", 1, 2));
		fs::last_write_time(p.root / "2.flac", fs::last_write_time(p.root / "1.flac"));
		p.scan();
		const int64_t apple = p.track("1.flac").id, berry = p.track("2.flac").id;
		p.lib.set_rating(apple, 9);
		p.lib.set_rating(berry, 3);
		if (again) Db(p.file).exec("UPDATE files SET again = 1 WHERE name = '1.flac'");
		p.rename("1.flac", "x");
		p.rename("2.flac", "1.flac");
		p.rename("x", "2.flac");
		p.scan();
		p.scan();
		if (again) {
			EXPECT_EQ(p.track("2.flac").title, "Apple");
			EXPECT_EQ(p.track("1.flac").title, "Berry");
			EXPECT_EQ(p.track("2.flac").rating, 9);
			EXPECT_EQ(p.track("1.flac").rating, 3);
		}
		EXPECT_EQ(p.tracks().size(), 2u);
		EXPECT_EQ(p.lib.summary().missing_files, 0);
	}
}

// A file gets names and the name of one that came later, of which nothing was said and which is deleted: that was another
// recording, and not this one taken in when only half of it had been copied.
TEST(KnownAgain, NamesWrittenAndAtThePlaceOfOneThatCameLater) {
	for (const int signature : {5, 4})
		for (const bool named : {true, false}) {
			SCOPED_TRACE(std::to_string(signature) + (named ? ", the other has names" : ", the other has none"));
			Place p("came-later");
			p.put("a.wav", test_files::wav(1, 8000, 16, noise(8000 * 32, 1, 1)));
			p.tag("a.wav", {{"title", "Apple"}, {"artist", "Ann"}});
			p.scan();
			const int64_t track = p.track("a.wav").id;
			p.lib.set_rating(track, 8);
			p.put("b.wav", test_files::wav(1, 8000, 16, noise(8000 * 21, 2, 1)));
			if (named) p.tag("b.wav", {{"title", "Berry"}, {"artist", "Bob"}});
			p.scan();
			if (signature != 5) p.sign_as(track, file_signature(p.at("a.wav"), signature));
			fs::remove(p.root / "b.wav");
			p.tag("a.wav", {{"title", "An apple a day, " + std::string(3000, 'a')}});
			p.rename("a.wav", "b.wav");
			p.scan();
			EXPECT_EQ(p.row(track).path, p.at("b.wav"));
			EXPECT_EQ(p.row(track).rating, 8);
			EXPECT_TRUE(p.row(track).present);
			EXPECT_EQ(p.tracks().size(), 1u);
		}
}

// The last file of a folder goes to the name of one that came later and is called something else now: it is there, and not
// perhaps away with its folder.
TEST(KnownAgain, TheLastOfAFolderAtAnothersName) {
	Place p("last");
	p.put("In/old.wav", test_files::wav(1, 8000, 16, noise(16001, 1, 1)));
	p.put("Album/01.wav", test_files::wav(1, 8000, 16, noise(16002, 2, 1)));
	p.scan();
	const int64_t old = p.track("In/old.wav").id;
	p.lib.set_rating(old, 8);
	p.put("Album/02.wav", test_files::wav(1, 8000, 16, noise(16003, 3, 1)));
	p.scan();
	const int64_t third = p.track("Album/02.wav").id;
	p.rename("Album/02.wav", "Album/03.wav");
	p.rename("In/old.wav", "Album/02.wav");
	const ScanResult r = p.scan();
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(p.row(old).path, p.at("Album/02.wav"));
	EXPECT_EQ(p.row(old).rating, 8);
	EXPECT_TRUE(p.row(old).present);
	EXPECT_EQ(p.row(third).path, p.at("Album/03.wav"));
	EXPECT_EQ(p.tracks().size(), 3u);
}

// A playlist's entry whose file went and was forgotten is found again when it is back at its place: also where another file had the name
// meanwhile, and where the library folder has moved.
TEST(KnownAgain, AnEntryWhoseFileIsBack) {
	int64_t clock = 1700000000;
	for (const std::string how : {"another had its name", "the folder moved"}) {
		SCOPED_TRACE(how);
		Place p("entry");
		p.lib.set_clock([&] { return clock; });
		const Bytes apple = tagged("Apple", "Ann", 20, 1);
		p.put("1.flac", apple);
		p.put("2.flac", tagged("Cherry", "Cid", 2, 3));
		p.scan();
		const int64_t list = p.lib.add_playlist("Mix");
		p.lib.add_to_playlist(list, {PlaylistAddition{p.track("1.flac").id, {}, {}, {}, {}, 0}});
		fs::remove(p.root / "1.flac");
		if (how == "another had its name") p.put("1.flac", tagged("Berry", "Bob", 3, 2));
		for (int days = 0; days <= 40; days += 10, clock += 10 * 86400) p.scan();
		ASSERT_EQ(p.lib.summary().missing_files, 0);
		ASSERT_EQ(p.lib.playlist_entries(list).at(0).track.path, p.at("1.flac"));
		fs::path to = p.root;
		if (how == "the folder moved") {
			to = p.root.parent_path() / "elsewhere";
			fs::rename(p.root, to);
			ASSERT_TRUE(p.lib.relocate_root(p.lib.look_at_relocation(p.id, to.generic_string())));
			p.root = to;
		}
		p.put("1.flac", apple);
		p.scan();
		p.scan();
		const auto entries = p.lib.playlist_entries(list);
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_TRUE(entries[0].there);
		EXPECT_EQ(entries[0].track.path, p.at("1.flac"));
		EXPECT_EQ(entries[0].track.title, "Apple");
	}
}

// A computer whose clock is wrong for a day forgets nothing by it; what is away for thirty days is forgotten.
TEST(KnownAgain, AClockThatIsWrongForADay) {
	const int64_t right = 1700000000, day = 86400;
	for (const int64_t wrong : {(int64_t)5000, right + 400 * day}) {
		SCOPED_TRACE(wrong);
		Place p("clock");
		int64_t clock = right;
		p.lib.set_clock([&] { return clock; });
		p.put("1.flac", tagged("Apple", "Ann", 1, 1));
		p.put("2.flac", tagged("Berry", "Bob", 1, 2));
		p.scan();
		p.lib.set_rating(p.track("1.flac").id, 9);
		fs::remove(p.root / "1.flac");
		p.scan();
		clock = right + 2 * day;
		p.scan();
		clock = wrong;
		p.scan();
		fs::remove(p.root / "2.flac");                                // gone while the clock was wrong
		p.put("3.flac", tagged("Cherry", "Cid", 1, 3));
		p.scan();
		clock = right + 3 * day;
		p.scan();
		clock = right + 4 * day;
		p.scan();
		EXPECT_EQ(p.lib.summary().missing_files, 2);
		for (int i = 0; i < 5; ++i) clock += 9 * day, p.scan();
		EXPECT_EQ(p.lib.summary().missing_files, 0);
	}
}

// A library folder with a disk mounted in it, whose place goes with the disk: that is not deleted music, however long it
// takes. A folder that was deleted is.
TEST(KnownAgain, ADiskWhosePlaceGoesWithIt) {
	Place p("disks");
	int64_t clock = 1700000000;
	p.lib.set_clock([&] { return clock; });
	const std::string disk = p.at("disk");
	p.put("disk/Album/1.flac", tagged("Apple", "Ann", 1, 1));
	p.put("folder/2.flac", tagged("Berry", "Bob", 1, 2));
	p.put("3.flac", tagged("Cherry", "Cid", 1, 3));
	test_system::set_variable("ARIETTA_TEST_DISKS", disk.c_str());
	p.scan();
	const int64_t apple = p.track("disk/Album/1.flac").id;
	p.lib.set_rating(apple, 9);
	test_system::unset_variable("ARIETTA_TEST_DISKS");
	const fs::path aside = p.root.parent_path() / "aside";
	fs::rename(p.root / "disk", aside);
	fs::remove_all(p.root / "folder");
	for (int i = 0; i < 9; ++i) p.scan(), clock += 9 * 86400;
	EXPECT_EQ(p.lib.summary().missing_files, 1);
	fs::rename(aside, p.root / "disk");
	p.scan();
	EXPECT_TRUE(p.row(apple).present);
	EXPECT_EQ(p.row(apple).rating, 9);
	// Kept in a plain folder there from now on, and deleted.
	fs::remove_all(p.root / "disk");
	for (int i = 0; i < 9; ++i) p.scan(), clock += 9 * 86400;
	EXPECT_EQ(p.lib.summary().missing_files, 0);
}

// Another player's record names files by the ends of their paths: an album that was moved is not there twice, and one that is gone altogether is
// still known by where it was.
TEST(KnownAgain, AnImportGoesByTheFilesThatAreThere) {
	Place p("import");
	p.put("Old/Ann/One/01.flac", tagged("Apple", "Ann", 1, 1));
	p.scan();
	const int64_t gone = p.tracks().at(0).id;
	// (Two recordings of one name, so that the second is not the first moved.)
	fs::remove_all(p.root / "Old");
	p.put("New/Ann/One/01.flac", tagged("Apple", "Anne-Marie", 40, 2));
	p.scan();
	ASSERT_EQ(p.lib.summary().missing_files, 1);
	const int64_t there = p.tracks().at(0).id;
	ASSERT_NE(there, gone);
	PlayerRecord record;
	record.kind = "strawberry", record.name = "Strawberry";
	ImportedTrack t;
	t.path = "/home/somebody/Music/Ann/One/01.flac";
	t.title = "Apple";
	t.rating = 8;
	record.tracks = {t};
	ImportReport report = p.lib.import_player(record, true);
	EXPECT_EQ(report.unclear, 0);
	EXPECT_EQ(p.row(there).rating, 8);
	EXPECT_EQ(p.row(gone).rating, 0);
	record.tracks[0].path = p.at("Old/Ann/One/01.flac");
	record.tracks[0].rating = 6;
	p.lib.import_player(record, true);
	EXPECT_EQ(p.row(gone).rating, 6);
}

// The records of a folder of files made elsewhere have the signatures of an Arietta before: what the library has read again since
// is the same music all the same, and nothing is made anew or taken for another's.
TEST(KnownAgain, WhatWasMadeFromFilesSignedByAnOlderArietta) {
	Place p("card");
	for (unsigned i = 1; i <= 3; ++i) p.put("Ann/0" + std::to_string(i) + ".flac", tagged("Song " + std::to_string(i), "Ann", 1, i));
	p.scan();
	ConvertJob job;
	const fs::path card = p.root.parent_path() / "card";
	fs::create_directories(card);
	job.folder = card.generic_string();
	job.helper = ARIETTA_PROBE_PATH;
	job.options.as = EncodeAs::Wav;
	job.in_step = true;
	const auto ask = [&] {
		job.tracks.clear();
		for (const TrackRow& t : p.tracks()) job.tracks.push_back(t.id);
		job.owners.assign(job.tracks.size(), "album:1");
	};
	for (const TrackRow& t : p.tracks()) p.sign_as(t.id, file_signature(t.path, 4));
	ask();
	ConvertReport r = convert_tracks(p.lib, job);
	ASSERT_EQ(r.made, 3u);
	// Read again by this Arietta: the same files, signed in its way; and one of them moved.
	Db(p.file).exec("UPDATE files SET again = 1");
	p.scan();
	ask();
	r = convert_tracks(p.lib, job);
	EXPECT_EQ(r.made, 0u);
	EXPECT_EQ(r.kept, 3u);
	EXPECT_TRUE(r.problems.empty());
	size_t files = 0;
	for (const auto& e : fs::recursive_directory_iterator(card)) files += e.path().extension() == ".wav";
	EXPECT_EQ(files, 3u);
}

namespace {

// (Not taken into the test itself, where GCC 16 warns of what it is not.)
[[gnu::noinline]] Bytes mono_flac(const Bytes& pcm, const test_files::Fields& names) {
	return test_files::flac_with_block(test_files::flac_verbatim(1, 8000, pcm), 4, test_files::vorbis_comments(names));
}

}  // namespace

// Made-up listeners with a tagger that writes names of any length into files and calls them by those in one go, sheets that
// come, change and go, names written into the files by Arietta, scans that are stopped, and a second window that rates and
// corrects while the first one scans. Files are renamed, moved, numbered anew, taken out, replaced by other songs
// and brought back between scans; some begin with a library an Arietta before has signed. Each recording is one nobody else has.
// After every whole scan each file has just what was said of the recording in it, a playlist finds it, and one that is out
// has lost nothing when it is back. ARIETTA_TEST_SCAN_SEEDS="from:count" runs others than the usual ones.
TEST(ScannerTorture, ATaggerSheetsStoppedScansAndASecondWindow) {
	int from = 1, count = 40, wrong = 0;
	if (const char* seeds = std::getenv("ARIETTA_TEST_SCAN_SEEDS")) std::sscanf(seeds, "%d:%d", &from, &count);
	const bool aloud = std::getenv("ARIETTA_TEST_SCAN_STORY") != nullptr;
	for (int seed = from; seed < from + count && wrong < 10; ++seed) {
		std::mt19937 random((unsigned)seed * 2654435761u + 11);
		const auto n = [&](int lo, int hi) { return lo + (int)(random() % (unsigned)(hi - lo + 1)); };
		const std::string file = Place::fresh("torture");
		const fs::path base = fs::path(file).parent_path() / "music";
		const std::string folders[] = {"In", "Ann", "Ann/One", "aside"};             // (the last is outside the library)
		const auto folder = [&](int which) { return which == 3 ? base.parent_path() / "aside" : base / folders[which]; };
		for (int i = 0; i < 4; ++i) fs::create_directories(folder(i));
		{
			const Bytes stays = test_files::wav(1, 8000, 16, noise(3000, 1, 1));
			for (int i = 0; i < 3; ++i) std::ofstream(folder(i) / "stays.wav", std::ios::binary).write((const char*)stays.data(), (std::streamsize)stays.size());      // (an empty folder may be a disk that is away)
		}
		enum { Flac, Wave, WaveInfo, Ogg };
		struct Rec {
			int kind = Flac, seconds = 1;
			std::string title, artist;                                               // (empty: the file says nothing of itself)
			int rating = 0;
			std::string typed, written;                                              // the composer: said here; in the file
			int64_t track = 0;                                                       // its row, once it was seen
			int entry = -1;                                                          // its place in the playlist
			std::string at;                                                          // where it is
			std::pair<std::uintmax_t, fs::file_time_type> stat{};                    // as the last whole scan found it
			bool by_a_sheet = false;                                                 // and whether a sheet lay beside it then
		};
		std::vector<Rec> recs;
		std::string story, said;
		bool older = false;                                                       // the library was signed by an Arietta before
		const auto tell = [&](const std::string& what) {
			story += "\n  " + what;
			if (aloud) std::fprintf(stderr, "%s\n", what.c_str());
		};
		const auto shown = [&](const fs::path& p) { return p.lexically_relative(base).generic_string(); };
		const auto here = [&](int which) {
			std::vector<int> out;
			for (size_t i = 0; i < recs.size(); ++i)
				if (!recs[i].at.empty() && (which < 0 ? fs::path(recs[i].at).parent_path() != folder(3) : fs::path(recs[i].at).parent_path() == folder(which))) out.push_back((int)i);
			return out;
		};
		const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
		const auto new_time = [&](const std::string& p) { fs::last_write_time(p, old + std::chrono::seconds(10 * n(0, 5))); };
		struct Was {
			int rec;
			std::uintmax_t size;
			fs::file_time_type time;
			bool named;                                                          // whether it said then what it is
		};
		std::map<std::string, std::vector<Was>> ever;                              // what the library may know to have been at a path
		// Clearly another song, as the library understands it, than whatever it may know of that path.
		const auto clear = [&](const std::string& p, const Rec& r) {
			const auto at = ever.find(p);
			return at == ever.end() || std::all_of(at->second.begin(), at->second.end(), [&](const Was& w) {
				const Rec& o = recs[(size_t)w.rec];
				return r.kind != Ogg && o.kind != Ogg && !r.title.empty() && w.named && r.seconds != o.seconds;
			});
		};
		const char* const endings[] = {".flac", ".wav", ".wav", ".oga"};
		int fresh = 0;
		// (A sheet means the file of the same name with another ending where the one it names is not there: no two have one here.)
		const auto free_name = [&](int which, const std::string& ending) {
			for (;;) {
				const std::string p = (folder(which) / ((n(0, 3) ? ending.substr(1, 1) + std::to_string(n(1, 5)) : "x" + std::to_string(++fresh)) + ending)).generic_string();
				if (!fs::exists(p)) return p;
			}
		};
		const auto put_new = [&](const std::string& wanted, int which) {
			Rec r;
			r.kind = n(0, 3);
			// (TagLib 2.0 takes the mark off an Ogg FLAC file's last block now and then, and does not read such a file again:
			// the names are refused there and the file is left as it was.)
			if (r.kind == Ogg && TagLib::runtimeVersion() < TagLib::VersionNumber(2, 1)) r.kind = Flac;
			const int id = (int)recs.size();
			static const int lengths[] = {1, 11, 21, 32};
			r.seconds = lengths[n(0, 3)];
			if (r.kind != Wave) r.title = "Song " + std::to_string(id) + std::string((size_t)(id * 3), (char)('a' + id % 26)), r.artist = "Artist " + std::string(6, (char)('a' + id * 7 % 26));
			std::string p = wanted.empty() ? free_name(which, endings[r.kind]) : wanted;
			if (!wanted.empty()) r.kind = p.ends_with(".flac") ? Flac : p.ends_with(".oga") ? Ogg : r.kind == Wave ? Wave : WaveInfo;
			if (r.kind != Wave && r.title.empty()) r.title = "Song " + std::to_string(id), r.artist = "Artist";
			for (int i = 0; i < 4 && !clear(p, r); ++i) r.seconds = lengths[i];
			while (!clear(p, r) || (wanted.empty() && fs::exists(p))) {
				if (!wanted.empty()) return false;
				p = (folder(which) / ("y" + std::to_string(++fresh) + endings[r.kind])).generic_string();
			}
			const unsigned sound = (unsigned)(seed * 100 + id);
			Bytes data;
			if (r.kind == Flac) {
				data = mono_flac(noise((size_t)r.seconds * 8000, sound, 1), {{"TITLE", r.title}, {"ARTIST", r.artist}, {"ALBUM", "Album"}});
			} else if (r.kind == Ogg) {
				const Bytes pcm = noise((size_t)r.seconds * 8000, sound);
				std::vector<int16_t> stereo(pcm.size() / 2);
				std::memcpy(stereo.data(), pcm.data(), pcm.size());
				data = test_files::ogg_flac(stereo, 8000, r.title, r.artist);
				if (data.empty()) return false;
			} else {
				data = test_files::wav(1, 8000, 16, noise((size_t)r.seconds * 8000, sound, 1));
			}
			std::ofstream(p, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
			if (r.kind == WaveInfo && !write_names(p, {{"title", r.title}, {"artist", r.artist}, {"album", "Album"}}).ok) said += "\nno names into " + shown(p);
			new_time(p);
			r.at = p;
			recs.push_back(r);
			tell("recording " + std::to_string(id) + " (" + std::to_string(r.seconds) + " s" + (r.title.empty() ? ", no names" : "") + ") to " + shown(p));
			return true;
		};
		std::set<int> known;                                                      // recordings a whole scan has seen
		// A name for a file that is to be moved. (One the library does not know comes to no path where another was that it may be taken for.)
		const auto name_for = [&](int id, int which) {
			const Rec& r = recs[(size_t)id];
			for (;;)
				if (std::string p = free_name(which, endings[r.kind]); known.count(id) || clear(p, r)) return p;
		};
		const auto move = [&](int id, const std::string& to) {
			tell(shown(recs[(size_t)id].at) + " (" + std::to_string(id) + ") to " + shown(to));
			fs::rename(recs[(size_t)id].at, to);
			recs[(size_t)id].at = to;
		};
		// Other names into the file, by another program: the composer stays what it is.
		const auto tag = [&](int id) {
			Rec& r = recs[(size_t)id];
			// (An Ogg file of an older library is known by its music only as long as its pages have their numbers.)
			r.title = "Title " + std::to_string(n(1, 999)) + std::string((size_t)(n(0, 2) || (older && r.kind == Ogg) ? n(0, 30) : n(500, 9000)), (char)('a' + n(0, 25)));
			if (n(0, 1) || r.artist.empty()) r.artist = "Somebody " + std::string(5, (char)('a' + n(0, 25)));
			std::vector<NameChange> names = {{"title", r.title}, {"artist", r.artist}};
			if (n(0, 1)) names.push_back({"album", "Album " + std::to_string(n(1, 9))});
			if (n(0, 1)) names.push_back({"track", std::to_string(n(1, 20))});
			if (const NamesWrite w = write_names(r.at, names); !w.ok) said += "\nno names into " + shown(r.at) + ": " + w.problem;
			new_time(r.at);
			tell("names into " + shown(r.at) + " (" + std::to_string(id) + ")");
		};
		const auto sheet = [&](int which) {
			const fs::path p = folder(which) / "album.cue";
			if (n(0, 3) == 0) {
				fs::remove(p);
				tell("no sheet in " + shown(folder(which)));
				return;
			}
			std::string text = "REM " + std::to_string(n(1, 99999)) + "\n";
			int track = 0;
			for (const int id : here(which))
				if (n(0, 1)) text += "FILE \"" + fs::path(recs[(size_t)id].at).filename().generic_string() + "\" WAVE\n  TRACK 0" + std::to_string(++track % 10) + " AUDIO\n    TITLE \"T\"\n    INDEX 01 00:00:00\n";
			std::ofstream(p, std::ios::binary) << text;
			fs::last_write_time(p, old + std::chrono::milliseconds(++fresh));             // (none makes the time of one file that of another)
			tell("a sheet in " + shown(folder(which)));
		};
		Library lib(file);
		lib.add_root(base.generic_string());
		const int64_t list = lib.add_playlist("Mix");
		int entries = 0;
		// One word of the listener's about a recording the library has: by the first window or the second.
		const auto say = [&](Library& window, int id) {
			Rec& r = recs[(size_t)id];
			switch (n(0, 2)) {
			case 0: window.set_rating(r.track, r.rating = n(1, 10)); break;
			case 1:
				r.typed = "Composer " + std::to_string(++fresh);
				window.correct(r.track, "composer", r.typed);
				break;
			default:
				if (r.entry < 0) window.add_to_playlist(list, {PlaylistAddition{r.track, {}, {}, {}, {}, 0}}), r.entry = entries++;
			}
		};
		const auto scan_now = [&](bool stopped, bool second_window) {
			for (const int id : here(-1)) {
				Rec& r = recs[(size_t)id];
				// Nobody can tell that a recording the library does not know, or not with this size and time, has come to a path
				// where another was of the very same; nor where a sheet lies beside one of the two, since that is in the time of the files
				// beside it, and the library then does not know that the two are alike.
				std::vector<Was>& was = ever[r.at];
				const auto same = [&] {
					return std::any_of(was.begin(), was.end(), [&](const Was& w) { return w.rec != id && w.size == fs::file_size(r.at) && w.time == fs::last_write_time(r.at); });
				};
				const auto sheet_beside = [](const std::string& file) { return fs::exists(fs::path(file).parent_path() / "album.cue"); };
				if (!(known.count(id) && !r.by_a_sheet && !sheet_beside(r.at) && r.stat == std::pair(fs::file_size(r.at), fs::last_write_time(r.at))) && same()) fs::last_write_time(r.at, old + std::chrono::seconds(1000 + ++fresh));
				was.push_back({id, fs::file_size(r.at), fs::last_write_time(r.at), !r.title.empty()});
			}
			ScanOptions options;
			options.helper = "/nonexistent/arietta-probe";
			options.workers = 1;
			options.step_seconds = n(0, 1) ? 0 : 2;
			int left = stopped ? n(0, 12) : -1;
			if (stopped) options.cancelled = [&] { return left-- <= 0; };
			std::thread window;
			std::vector<int> about;
			// (Of what it shows: a file whose number went with one that is gone has another since.)
			if (second_window)
				for (const int id : here(-1))
					if (TrackRow t; known.count(id) && lib.track(recs[(size_t)id].track, t) && t.path == recs[(size_t)id].at && n(0, 1)) about.push_back(id);
			std::string trouble;
			if (!about.empty())
				window = std::thread([&, wait = n(0, 3000)] {
					try {
						Library second(file);
						for (const int id : about) {
							std::this_thread::sleep_for(std::chrono::microseconds(wait));
							say(second, id);
						}
					} catch (const std::exception& e) {
						trouble = e.what();
					}
				});
			ScanResult r;
			try {
				r = scan(lib, options);
			} catch (const std::exception& e) {
				said += std::string("\nthe scan ended with \"") + e.what() + "\"";
			}
			if (window.joinable()) window.join();
			if (!trouble.empty()) said += "\nthe second window: " + trouble;
			tell(std::string(r.cancelled ? "stopped scan: " : "scan: ") + std::to_string(r.added) + " new, " + std::to_string(r.changed) + " changed, " + std::to_string(r.moved) + " moved, " + std::to_string(r.missing) + " gone" +
			     (about.empty() ? "" : ", a second window meanwhile"));
			if (aloud) {
				Db db(file);
				Statement f = db.prepare("SELECT f.id, f.path, f.size, f.mtime, COALESCE(f.signature, '-'), f.came, f.again, COALESCE(f.missing_since, 0), t.id, t.present, t.aside, COALESCE(t.rating, 0), t.title FROM files f LEFT JOIN tracks t ON t.file = f.id ORDER BY f.id, t.id");
				while (f.step()) {
					std::string line = "      ";
					for (int i = 0; i < 13; ++i) line += " " + f.text(i).substr(0, i == 1 ? 60 : 14);
					std::fprintf(stderr, "%s\n", line.c_str());
				}
			}
			return !r.cancelled;
		};
		const auto check = [&] {
			std::map<std::string, TrackRow> rows;
			std::vector<TrackRow> all;
			lib.find_by_rule("", all);
			for (TrackRow& t : all)
				if (!t.path.ends_with("stays.wav")) rows.emplace(t.path, std::move(t));
			const std::vector<PlaylistEntry> mix = lib.playlist_entries(list);
			for (const int id : here(-1)) {
				Rec& r = recs[(size_t)id];
				const auto at = rows.find(r.at);
				const std::string who = "\n" + shown(r.at) + " (" + std::to_string(id) + ") ";
				if (at == rows.end()) {
					said += who + "is not in the library";
					continue;
				}
				const TrackRow& t = at->second;
				if (t.rating != r.rating) said += who + "was rated " + std::to_string(r.rating) + " and has " + std::to_string(t.rating);
				if (lib.corrections(t.id) != (r.typed.empty() ? Said{} : Said{{"composer", r.typed}})) said += who + "has other corrections than \"" + r.typed + "\"";
				r.track = t.id;
				r.stat = {fs::file_size(r.at), fs::last_write_time(r.at)};
				r.by_a_sheet = fs::exists(fs::path(r.at).parent_path() / "album.cue");
				known.insert(id);
				rows.erase(at);
			}
			for (const auto& [p, t] : rows) said += "\n" + shown(p) + " is in the library and not there";
			for (size_t i = 0; i < recs.size(); ++i) {
				const Rec& r = recs[i];
				if (r.entry < 0) continue;
				const PlaylistEntry& e = mix.at((size_t)r.entry);
				const bool there = !r.at.empty() && fs::path(r.at).parent_path() != folder(3);
				if (e.there != there || (there && e.track.path != r.at) || e.track.path.find("/.gone-") != std::string::npos) said += "\nthe playlist has " + shown(e.track.path) + (e.there ? "" : " (gone)") + " for " + std::to_string(i);
			}
			for (int i = n(0, 4); i > 0; --i)
				if (const std::vector<int> some = here(-1); said.empty() && !some.empty()) say(lib, some[(size_t)n(0, (int)some.size() - 1)]);
		};
		const auto write_all = [&] {
			size_t typed = 0;
			for (const int id : here(-1)) typed += !recs[(size_t)id].typed.empty();
			NamesOptions options;
			options.helper = "/nonexistent/arietta-probe";
			const NamesResult r = write_library_names(lib, 0, 0, options);
			tell("Arietta writes names into " + std::to_string(r.written) + " files" + (r.already ? ", " + std::to_string(r.already) + " said so already" : ""));
			if (r.written != typed) said += "\nwritten " + std::to_string(r.written) + " of " + std::to_string(typed);
			for (const auto& [p, reason] : r.kept)
				if (reason != "the file is not there" || p.find("/.gone-") != std::string::npos) said += "\n" + shown(p) + " is not written to: " + reason;
			for (const int id : here(-1)) {
				Rec& rec = recs[(size_t)id];
				if (!rec.typed.empty()) rec.written = std::exchange(rec.typed, {});
				Tags tags;
				read_tags(rec.at, tags);
				if (tags.composers != (rec.written.empty() ? std::vector<std::string>{} : std::vector<std::string>{rec.written})) said += "\n" + shown(rec.at) + " does not say \"" + rec.written + "\"";
			}
		};
		for (int i = n(3, 6); i > 0; --i) put_new({}, n(0, 2));
		if (n(0, 1)) sheet(n(0, 2));
		scan_now(false, false);
		check();
		if (n(0, 1)) {
			tell("the library is an older Arietta's");
			older = true;
			Db db(file);
			for (const int id : here(-1)) {
				if (fs::file_size(recs[(size_t)id].at) < 3 * 65536) continue;            // (those it signed with their tags)
				Statement s = db.prepare("UPDATE files SET signature = ? WHERE id = (SELECT file FROM tracks WHERE id = ?)");
				s.bind(1, file_signature(recs[(size_t)id].at, 4)).bind(2, recs[(size_t)id].track).run();
			}
		}
		for (int round = 0; round < 7 && said.empty(); ++round) {
			if (n(0, 3) == 0) write_all();
			for (int i = n(1, 4); i > 0; --i) {
				const int what = n(1, 100), which = n(0, 2);
				const std::vector<int> some = here(which), aside = here(3);
				const auto any = [&](const std::vector<int>& of) { return of[(size_t)n(0, (int)of.size() - 1)]; };
				const auto ending = [&](int id) { return std::string(fs::path(recs[(size_t)id].at).extension().generic_string()); };
				if (what <= 12) {
					put_new({}, which);
				} else if (what <= 40 && !some.empty()) {
					// The tagger: names, and the file called by them, perhaps in another folder.
					const int id = any(some);
					tag(id);
					if (n(0, 4)) move(id, name_for(id, n(0, 2)));
				} else if (what <= 50 && !some.empty()) {
					const int id = any(some);
					move(id, name_for(id, n(0, 2)));
				} else if (what <= 65 && some.size() >= 2) {
					// Names go round among those of a kind, tagged on the way or not.
					std::vector<int> round_them;
					const std::string of = ending(any(some));
					for (const int id : some)
						if (ending(id) == of && known.count(id)) round_them.push_back(id);
					if (round_them.size() < 2) continue;
					for (const int id : round_them)
						if (n(0, 3) == 0) tag(id);
					std::string free = recs[(size_t)round_them[0]].at;
					move(round_them[0], (folder(3) / ("between" + of)).generic_string());
					for (size_t k = 1; k < round_them.size(); ++k) {
						const std::string was = recs[(size_t)round_them[k]].at;
						move(round_them[k], free);
						free = was;
					}
					move(round_them[0], free);
				} else if (what <= 78 && !some.empty()) {
					// One is taken out, and perhaps another song gets its name.
					const int id = any(some);
					const std::string was = recs[(size_t)id].at;
					move(id, free_name(3, ending(id)));
					if (n(0, 1)) put_new(was, which);
				} else if (what <= 90 && !aside.empty()) {
					const int id = any(aside);
					if (n(0, 2) == 0) tag(id);
					move(id, name_for(id, which));
				} else {
					sheet(which);
				}
			}
			while (n(0, 2) == 0 && said.empty()) scan_now(true, n(0, 1));
			if (said.empty() && scan_now(false, n(0, 1))) check();
		}
		if (!said.empty()) ADD_FAILURE() << "listener " << seed << ":" << said << "\nwhat was done:" << story, ++wrong;
	}
}
