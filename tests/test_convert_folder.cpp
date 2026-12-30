// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The folder the converter writes into, when everything that can go wrong does: any step on the disk that fails,
// the program ended at any of them, another program at work between any two (convert_folder.h).
#include <gtest/gtest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#endif

#include "engine/encoder.h"
#include "engine/file_swap.h"
#include "engine/m3u.h"
#include "engine/source.h"
#include "library/convert.h"
#include "library/convert_folder.h"
#include "library/library.h"
#include "library/scanner.h"
#include "tag_test_files.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

std::string bytes_of(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void put_bytes(const fs::path& path, const std::string& bytes) {
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), (std::streamsize)bytes.size());
}

// Every file in a folder, by its name in it; the hidden ones too.
std::map<std::string, std::string> all_in(const fs::path& folder) {
	std::map<std::string, std::string> out;
	std::error_code e;
	for (const auto& f : fs::recursive_directory_iterator(folder, e))
		if (f.is_regular_file()) out[f.path().lexically_relative(folder).generic_string()] = bytes_of(f.path());
	return out;
}

Names seen_in(const fs::path& folder) {
	Names out;
	for (const auto& [name, bytes] : all_in(folder))
		if (!fs::path(name).filename().generic_string().starts_with(".")) out.push_back(name);
	return out;
}

Names hidden_in(const fs::path& folder) {
	Names out;
	for (const auto& [name, bytes] : all_in(folder))
		if (fs::path(name).filename().generic_string().starts_with(".") && name != ".arietta-converted") out.push_back(name);
	return out;
}

// Music known by its first sample: 300 frames of one value.
Bytes music(int which) {
	Bytes pcm;
	for (int i = 0; i < 600; ++i) pcm.push_back((uint8_t)(which * 37 + 5)), pcm.push_back((uint8_t)(which % 100 + 1));
	return pcm;
}

Bytes song_file(int which, const std::string& title, int number, const std::string& album = "One") {
	return test_files::flac_with_block(test_files::flac_verbatim(2, 44100, music(which)), 4, test_files::vorbis_comments({{"TITLE", title}, {"ARTIST", "Ann"}, {"ALBUM", album}, {"TRACKNUMBER", std::to_string(number)}}));
}

// Which music a file holds; -1: none that can be decoded.
int heard_in(const fs::path& path) {
	try {
		TrackRef ref;
		ref.path = path.generic_string();
		const auto source = open_source(ref);
		const Bytes b = test_files::read_all(*source);
		const size_t frame = source->format().frame_bytes(), step = frame / source->format().channels;
		if (b.size() / frame != 300) return -1;
		for (int which = 0; which < 100; ++which) {
			const Bytes want = music(which);
			if (b[step - 2] == want[0] && b[step - 1] == want[1] && b[b.size() - 2] == want[0] && b[b.size() - 1] == want[1]) return which;
		}
	} catch (const std::exception&) {
	}
	return -1;
}

// A library of a few songs, and a folder for them.
struct Shelf {
	fs::path base, card;
	Library lib{":memory:"};
	int64_t root = 0;
	ConvertJob job;
	explicit Shelf(const std::string& name) : base(test_files::temp_dir() / name), card(base / "Card") {
		fs::remove_all(base);
		fs::create_directories(base / "Music");
		fs::create_directories(card);
		root = lib.add_root((base / "Music").generic_string());
		job.folder = card.generic_string();
		job.helper = "/nonexistent/arietta-probe";      // here, where the steps can be watched
		job.playlist = "Car";
		job.in_step = true;
	}
	void rip(int which, const std::string& title, int number, const std::string& album = "One") {
		const Bytes b = song_file(which, title, number, album);
		put_bytes(base / "Music" / (std::to_string(which) + ".flac"), std::string(b.begin(), b.end()));
	}
	void scan() {
		ScanOptions options;
		options.helper = job.helper;
		options.workers = 1;
		arietta::scan(lib, options);
	}
	int64_t id(int which) {
		for (const TrackRow& t : lib.tracks_under(root, ""))
			if (fs::path(t.path).stem() == std::to_string(which)) return t.id;
		return 0;
	}
	ConvertReport put(const std::vector<int>& songs, const std::string& owner = "playlist:7") {
		job.tracks.clear();
		for (const int which : songs) job.tracks.push_back(id(which));
		job.owners.assign(songs.size(), owner);
		return convert_tracks(lib, job);
	}
	// What each line of the list leads to.
	std::vector<int> listed(const std::string& name = "Car.m3u8") {
		std::vector<int> out;
		PlaylistFile list;
		if (read_playlist((card / name).generic_string(), list))
			for (const PlaylistFileEntry& entry : list.entries) out.push_back(heard_in(entry.ref.path));
		return out;
	}
};

struct Watched {
	explicit Watched(FileSteps steps) { watch_file_steps(std::move(steps)); }
	~Watched() { watch_file_steps({}); }
};

std::string all_of(const ConvertReport& r) {
	std::string out;
	for (const auto& [what, why] : r.problems) out += what + ": " + why + "\n";
	for (const std::string& n : r.notes) out += n + "\n";
	return out;
}

// --- One at a time ----------------------------------------------------------------------------------

}  // namespace

// Two jobs into one folder at once: the record of the one that ended last knew nothing of the other's files.
TEST(ConvertFolder, OneJobAtATimeHasTheFolder) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-two-jobs");
	shelf.rip(1, "Apple", 1), shelf.rip(2, "Berry", 2);
	shelf.scan();
	ConvertJob other = shelf.job;
	other.playlist.clear();
	other.tracks = {shelf.id(2)};
	other.owners = {"album:1"};
	shelf.job.tracks = {shelf.id(1)};
	shelf.job.owners = {"playlist:7"};
	ConvertReport second;
	bool asked = false;
	const ConvertReport first = convert_tracks(shelf.lib, shelf.job, [&](const ConvertProgress&) {
		if (asked) return;
		asked = true;
		second = convert_tracks(shelf.lib, other);
	});
	EXPECT_EQ(first.made, 1u) << all_of(first);
	if (second.made == 0) {
		ASSERT_EQ(second.problems.size(), 1u);
		EXPECT_NE(second.problems[0].second.find("another Arietta is writing files into this folder"), std::string::npos) << all_of(second);
		second = convert_tracks(shelf.lib, other);
	}
	EXPECT_EQ(second.made, 1u) << all_of(second);
	EXPECT_EQ(convert_plan(shelf.lib, other).current, 1u) << "the folder's record has lost it";
	EXPECT_EQ(convert_plan(shelf.lib, shelf.job).current, 1u);
	EXPECT_EQ(hidden_in(shelf.card), Names{});
}

// A text of somebody's own put under the record's name while a job ran was written over.
TEST(ConvertFolder, WhatIsPutUnderTheRecordsNameMeanwhileStays) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	for (const bool record_there : {false, true}) {
		SCOPED_TRACE(record_there);
		Shelf shelf("folder-record-taken");
		shelf.rip(1, "Apple", 1), shelf.rip(2, "Berry", 2);
		shelf.scan();
		if (record_there) shelf.put({2});
		shelf.job.tracks = {shelf.id(1)};
		shelf.job.owners = {"playlist:7"};
		bool put = false;
		const ConvertReport r = convert_tracks(shelf.lib, shelf.job, [&](const ConvertProgress& p) {
			if (put || p.done == 0) return;
			put = true;
			put_bytes(shelf.base / "mine", "a shopping list");
			fs::rename(shelf.base / "mine", shelf.card / ".arietta-converted");
		});
		ASSERT_TRUE(put);
		EXPECT_EQ(r.problems.size(), 1u) << all_of(r);
		EXPECT_EQ(bytes_of(shelf.card / ".arietta-converted"), "a shopping list");
		// Moved away by whoever sees it, all of the folder is known: nothing of it was forgotten.
		fs::remove(shelf.card / ".arietta-converted");
		EXPECT_EQ(convert_plan(shelf.lib, shelf.job).current, 1u);
		EXPECT_EQ(shelf.put({1}).made, 0u);
		EXPECT_EQ(hidden_in(shelf.card), Names{});
	}
}

// A record that could not be written left the folder out of step for good: the next job knew none of the files.
TEST(ConvertFolder, ARecordThatCouldNotBeWrittenIsWrittenNextTime) {
	if (!can_encode(EncodeAs::Flac) || !can_encode(EncodeAs::Wav)) GTEST_SKIP() << "this FFmpeg cannot make FLAC or WAV";
	Shelf shelf("folder-record-lost");
	for (int i = 1; i <= 3; ++i) shelf.rip(i, "Song", i);
	shelf.scan();
	ASSERT_EQ(shelf.put({1, 2, 3}).made, 3u);
	shelf.job.options.as = EncodeAs::Wav;
	const std::string record = (shelf.card / ".arietta-converted").generic_string();
	{
		Watched watched([&](const char* what, const std::string& path) { return std::string_view(what) == "make" && is_working_copy_name(path, record) ? ENOSPC : 0; });
		const ConvertReport r = shelf.put({1, 2, 3});
		EXPECT_EQ(r.made, 3u);
		EXPECT_EQ(r.problems.size(), 1u) << all_of(r);
	}
	const ConvertReport r = shelf.put({1, 2});
	EXPECT_EQ(r.made, 0u) << all_of(r);
	EXPECT_EQ(r.problems.size(), 0u) << all_of(r);
	EXPECT_EQ(seen_in(shelf.card), (Names{"Ann/One/01 Song.wav", "Ann/One/02 Song.wav", "Car.m3u8"}));
	EXPECT_EQ(shelf.listed(), (std::vector<int>{1, 2}));
	EXPECT_EQ(hidden_in(shelf.card), Names{});
}

// --- What is known, and how -------------------------------------------------------------------------

// A file left as current was known by its length alone, and that was taken for proof that the same song in another
// format can go: with another's file of that length under its name, the last good one went.
TEST(ConvertFolder, WhatIsThereIsLookedAtBeforeAnotherFormatGoes) {
	if (!can_encode(EncodeAs::Flac) || !can_encode(EncodeAs::Wav)) GTEST_SKIP() << "this FFmpeg cannot make FLAC or WAV";
	Shelf shelf("folder-other-format");
	shelf.rip(1, "Song", 1);
	shelf.scan();
	shelf.job.options.as = EncodeAs::Wav;
	ASSERT_EQ(shelf.put({1}).made, 1u);
	shelf.job.options.as = EncodeAs::Flac;
	shelf.job.in_step = false;
	ASSERT_EQ(shelf.put({1}).made, 1u);
	const fs::path flac = shelf.card / "Ann/One/01 Song.flac";
	const std::string mine(fs::file_size(flac), 'x');
	const auto time = fs::last_write_time(flac);
	put_bytes(flac, mine);
	fs::last_write_time(flac, time);
	shelf.job.in_step = true;
	const ConvertReport r = shelf.put({1});
	EXPECT_EQ(r.removed, 0u) << all_of(r);
	EXPECT_EQ(heard_in(shelf.card / "Ann/One/01 Song.wav"), 1) << "the last good one is gone";
	EXPECT_TRUE(bytes_of(flac) == mine);
	EXPECT_EQ(shelf.listed(), (std::vector<int>{1})) << "the list leads to the one that is the song";
}

// "Are made again" took two jobs where another's file was as long as the one that had been made there.
TEST(ConvertFolder, MadeAgainInOneGo) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-again");
	shelf.rip(1, "Song", 1), shelf.rip(2, "Song", 2);
	shelf.scan();
	ASSERT_EQ(shelf.put({1, 2}).made, 2u);
	const fs::path file = shelf.card / "Ann/One/01 Song.flac";
	put_bytes(file, std::string(fs::file_size(file), 'x'));
	shelf.job.replace = true;
	const ConvertReport r = shelf.put({1, 2});
	EXPECT_EQ(r.made, 2u) << all_of(r);
	EXPECT_EQ(heard_in(file), 1);
}

// Each new file is on the disk before it has its place, and what is about to be done is noted there before.
TEST(ConvertFolder, NothingHasItsPlaceBeforeItIsOnTheDisk) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-flushed");
	shelf.rip(1, "Song", 1), shelf.rip(2, "Song", 2);
	shelf.scan();
	std::set<std::string> on_disk;
	size_t placed = 0;
	Watched watched([&](const char* what, const std::string& path) {
		if (std::string_view(what) == "flush") on_disk.insert(path);
		if (std::string_view(what) == "name" && path.find(".writing") != std::string::npos) {
			++placed;
			EXPECT_TRUE(on_disk.count(path)) << path;
			EXPECT_TRUE(on_disk.count((shelf.card / ".arietta-converting").generic_string()));
		}
		return 0;
	});
	const ConvertReport r = shelf.put({1, 2});
	EXPECT_EQ(r.made, 2u) << all_of(r);
	EXPECT_EQ(placed, 4u) << "two songs, the list and the record";
}

// The folder given by a relative name: the list's lines had that name in them twice.
TEST(ConvertFolder, AFolderGivenByARelativeName) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-relative");
	shelf.rip(1, "Song", 1);
	shelf.scan();
	const fs::path here = fs::current_path();
	fs::current_path(shelf.base);
	shelf.job.folder = "New";
	const ConvertReport r = shelf.put({1});
	fs::current_path(here);
	EXPECT_EQ(r.made, 1u) << all_of(r);
	EXPECT_NE(bytes_of(shelf.base / "New/Car.m3u8").find("\nAnn/One/01 Song.flac"), std::string::npos) << bytes_of(shelf.base / "New/Car.m3u8");
	shelf.job.folder = (shelf.base / "New").generic_string();
	EXPECT_EQ(shelf.put({1}).made, 0u);
	// Nothing to make, and no folder: none is left behind.
	shelf.job.folder = (shelf.base / "None").generic_string();
	shelf.job.playlist.clear();
	fs::remove(shelf.base / "Music/1.flac");
	EXPECT_EQ(shelf.put({1}).problems.size(), 1u);
	EXPECT_FALSE(fs::exists(shelf.base / "None"));
}

// A file of somebody's own under the name of the notes, known under another name too: it was emptied.
TEST(ConvertFolder, AFileUnderTheNotesNameIsLeftAsItIs) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-notes-name");
	shelf.rip(1, "Song", 1);
	shelf.scan();
	put_bytes(shelf.card / ".arietta-converting", "my original");
	EXPECT_EQ(shelf.put({1}).made, 0u);
	EXPECT_EQ(bytes_of(shelf.card / ".arietta-converting"), "my original");
	// The beginning of Arietta's own, which a power cut left, is none.
	put_bytes(shelf.card / ".arietta-converting", "arietta-conv");
	EXPECT_EQ(shelf.put({1}).made, 1u);
}

// Stopped where there is nothing to make: nothing is removed either.
TEST(ConvertFolder, StoppedBeforeWhatGoes) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-stopped");
	shelf.rip(1, "Song", 1), shelf.rip(2, "Song", 2);
	shelf.scan();
	ASSERT_EQ(shelf.put({1, 2}).made, 2u);
	shelf.job.cancelled = [] { return true; };
	ConvertReport r = shelf.put({2});
	EXPECT_TRUE(r.cancelled);
	EXPECT_EQ(r.removed, 0u);
	EXPECT_EQ(shelf.listed(), (std::vector<int>{1, 2}));
	// No note can be made, and the file was changed: it is not even moved out of the way.
	shelf.job.cancelled = {};
	std::string changed;
	for (const auto& f : fs::recursive_directory_iterator(shelf.card))
		if (f.path().filename() == "01 Song.flac") {
			changed = f.path().generic_string();
			std::string bytes = bytes_of(f.path());
			bytes[bytes.size() / 2] ^= 1;
			put_bytes(f.path(), bytes);
		}
	bool moved = false;
	{
		const Watched watch([&](const char* step, const std::string& path) {
			moved = moved || !fs::exists(changed);
			return std::string(step) == "write" && path.ends_with(".arietta-converting") ? ENOSPC : 0;
		});
		r = shelf.put({2});
	}
	EXPECT_FALSE(moved);
	EXPECT_TRUE(fs::exists(changed));
}

// The song a file was made from was cut short since: then what was made is the only one that plays.
TEST(ConvertFolder, WhatWasMadeStaysWhereTheMusicIsCutShort) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-cut-short");
	shelf.job.folder = (shelf.base / "Music/Copies").generic_string();
	shelf.rip(1, "Song", 1), shelf.rip(2, "Song", 2);
	shelf.scan();
	ASSERT_EQ(shelf.put({1, 2}).made, 2u);
	fs::resize_file(shelf.base / "Music/1.flac", 64);
	EXPECT_EQ(shelf.put({2}).removed, 0u);
	EXPECT_TRUE(fs::exists(shelf.base / "Music/Copies/Ann/One/01 Song.flac"));
}

// The disk with the music away, and a record that does not say which song its files are: the list there was replaced
// by one without a line.
TEST(ConvertFolder, AListIsNotEmptiedWhileTheMusicIsAway) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-away");
	shelf.rip(1, "Song", 1), shelf.rip(2, "Song", 2);
	shelf.scan();
	ASSERT_EQ(shelf.put({1, 2}).made, 2u);
	std::string kept, line;
	{
		std::ifstream in(shelf.card / ".arietta-converted", std::ios::binary);
		while (std::getline(in, line))
			if (std::count(line.begin(), line.end(), '\t') < 4) kept += line + "\n";
	}
	put_bytes(shelf.card / ".arietta-converted", kept);
	fs::rename(shelf.base / "Music", shelf.base / "Away");
	const ConvertReport r = shelf.put({1, 2});
	EXPECT_EQ(shelf.listed(), (std::vector<int>{1, 2})) << all_of(r);
	EXPECT_EQ(seen_in(shelf.card), (Names{"Ann/One/01 Song.flac", "Ann/One/02 Song.flac", "Car.m3u8"}));
}

// Into a folder of the library: what is there is music another track of the same job is still to be made from. The new
// file took its place first, and that track was then made from the new file.
TEST(ConvertFolder, MusicInTheFolderIsReadBeforeItGivesWay) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-music-in-it");
	const fs::path copies = shelf.base / "Music/Copies", apple = copies / "Ann/One/01 Apple.flac";
	shelf.job.folder = copies.generic_string();
	shelf.job.in_step = false;
	shelf.job.playlist.clear();
	shelf.rip(1, "Apple", 1);
	shelf.scan();
	ASSERT_EQ(shelf.put({1}).made, 1u);
	// The listener's own is there by now, as long as the one that was made, of which an old record says no more.
	const Bytes mine = song_file(2, "Mine", 1);
	put_bytes(apple, std::string(mine.begin(), mine.end()));
	std::istringstream before(bytes_of(copies / ".arietta-converted"));
	std::string record;
	for (std::string line; std::getline(before, line);) {
		if (line.find("\tsum\t") != std::string::npos) continue;
		std::vector<std::string> f;
		std::istringstream fields(line);
		for (std::string one; std::getline(fields, one, '\t');) f.push_back(one);
		if (f.size() == 4 && f[0].ends_with("Apple.flac")) line = f[0] + "\t" + f[1] + "\t" + std::to_string(mine.size()) + "\t" + f[3];
		record += line + "\n";
	}
	put_bytes(copies / ".arietta-converted", record);
	shelf.scan();
	shelf.job.replace = true;
	shelf.job.owners.clear();
	shelf.job.tracks = {shelf.id(1)};
	for (const TrackRow& t : shelf.lib.tracks_under(shelf.root, ""))
		if (t.title == "Mine") shelf.job.tracks.push_back(t.id);
	ASSERT_EQ(shelf.job.tracks.size(), 2u);
	const ConvertReport r = convert_tracks(shelf.lib, shelf.job);
	EXPECT_EQ(r.made, 2u) << all_of(r);
	EXPECT_EQ(heard_in(apple), 1);
	EXPECT_EQ(heard_in(copies / "Ann/One/01 Mine.flac"), 2) << all_of(r);
	EXPECT_EQ(bytes_of(copies / "Ann/One/01 Apple (2).flac"), std::string(mine.begin(), mine.end()));
}

// What begins as a working copy's name does and is none was removed, a day old, wherever files were made.
TEST(ConvertFolder, OnlyItsOwnLeftoversGo) {
	if (!can_encode(EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("folder-leftovers");
	shelf.rip(1, "Song", 1);
	shelf.scan();
	const auto old = fs::file_time_type::clock::now() - std::chrono::hours(72);
	const Names theirs = {".arietta-0123456789abcdef.writing-notes", ".arietta-0123456789abcdef-0123456789abcdef.writing.flac", ".arietta-0123456789abcdef.writing"};
	for (const std::string& name : theirs)
		for (const fs::path& folder : {shelf.card, shelf.card / "Ann/One"}) put_bytes(folder / name, "mine"), fs::last_write_time(folder / name, old);
	EXPECT_EQ(shelf.put({1}).made, 1u);
	for (const std::string& name : theirs)
		for (const fs::path& folder : {shelf.card, shelf.card / "Ann/One"}) EXPECT_EQ(bytes_of(folder / name), "mine") << folder / name;
	// Beside a file that is about to be written into, only what was a copy of that very file.
	const std::string file = (shelf.base / "Music/1.flac").generic_string(), other = (shelf.base / "Music/2.flac").generic_string();
	const std::string its = working_copy_name(file), others = working_copy_name(other), today = working_copy_name(file);
	for (const std::string& name : {its, others, today}) put_bytes(name, "x");
	fs::last_write_time(its, old), fs::last_write_time(others, old);
	put_bytes(shelf.base / "Music" / theirs[0], "mine"), fs::last_write_time(shelf.base / "Music" / theirs[0], old);
	clear_left_copies({file});
	EXPECT_FALSE(fs::exists(its));
	EXPECT_TRUE(fs::exists(others) && fs::exists(today) && fs::exists(shelf.base / "Music" / theirs[0]));
}

// --- The one place a file gets its name -------------------------------------------------------------

// Where the file system can neither refuse a taken name in one step nor give a file two names (some network
// folders): the name is kept with an empty file first. It was looked at, and then written over. (Windows refuses in one step.)
#ifndef _WIN32
TEST(FileSwap, AFreePlaceIsTakenOnlyWhileItIsFree) {
	const fs::path folder = test_files::temp_dir() / "swap-free-place";
	fs::remove_all(folder);
	const std::string to = (folder / "song.flac").generic_string(), copy = working_copy_name(to);
	for (const bool comes : {false, true}) {
		SCOPED_TRACE(comes);
		fs::remove(to);
		put_bytes(copy, "new");
		Watched watched([&](const char* what, const std::string&) {
			const std::string_view step = what;
			if (step == "claimed" && comes) put_bytes(folder / "their", "theirs"), fs::rename(folder / "their", to);
			return step == "name" ? EINVAL : step == "link" ? EPERM : 0;
		});
		EXPECT_EQ(take_free_place(copy, to, nullptr), comes ? Placed::Taken : Placed::Yes);
		EXPECT_EQ(bytes_of(to), comes ? "theirs" : "new");
		EXPECT_EQ(fs::exists(copy), comes);
		if (!comes) {
			put_bytes(copy, "newer");
			EXPECT_EQ(take_free_place(copy, to, nullptr), Placed::Taken);
			EXPECT_EQ(bytes_of(to), "new");
		}
	}
}
#endif

#ifdef __linux__
// What a file manager keeps beside a file (its rating, tags) went without a word where the disk was full.
TEST(FileSwap, ACopyWithoutWhatIsKeptBesideTheFileIsNone) {
	const fs::path folder = test_files::temp_dir() / "swap-attributes";
	fs::remove_all(folder);
	put_bytes(folder / "song.flac", "music");
	const std::string file = (folder / "song.flac").generic_string();
	if (::setxattr(file.c_str(), "user.baloo.rating", "8", 1, 0) != 0) GTEST_SKIP() << "nothing can be kept beside files here";
	const std::string copy = working_copy_name(file);
	std::string why;
	{
		const auto made = WorkingFile::copy(file, copy, &why);
		ASSERT_NE(made, nullptr) << why;
		char value[8] = {};
		EXPECT_EQ(::getxattr(copy.c_str(), "user.baloo.rating", value, sizeof value), 1);
		EXPECT_EQ(value[0], '8');
	}
	EXPECT_FALSE(fs::exists(copy));
	Watched watched([](const char* what, const std::string& name) { return std::string_view(what) == "attribute" && name == "user.baloo.rating" ? ENOSPC : 0; });
	EXPECT_EQ(WorkingFile::copy(file, copy, &why), nullptr);
	EXPECT_NE(why.find("rating"), std::string::npos) << why;
	EXPECT_FALSE(fs::exists(copy));
}
#endif

namespace {

// --- Everything that can go wrong -------------------------------------------------------------------

// A folder with a past, and a job that does everything at once: songs that trade their numbers in a ring, one made
// anew since its music changed, one new, two that go, a list written anew, a file and a list of the listener's own,
// and now and then a record of before, another kind of file, or all made again. At one step of the job, of chance,
// something happens; and afterwards the same job again, with nothing in its way, puts everything right.
struct Trouble {
	explicit Trouble(unsigned seed) : r(seed * 2654435761u + 7), shelf("convert-trouble") {}
	std::mt19937 r;
	Shelf shelf;
	std::map<std::string, std::string> theirs;    // the listener's files, that must be somewhere to the byte
	std::set<std::string> put_there;              // and all they ever put there, whatever they did with it since
	std::map<int, std::string> last;              // what is on the card of songs that are nowhere else any more
	std::vector<int> songs;
	std::string story;
	bool as_wav = false, again = false;

	int n(int lo, int hi) { return lo + (int)(r() % (unsigned)(hi - lo + 1)); }
	bool maybe(int percent) { return n(1, 100) <= percent; }
	void tell(const std::string& what) { story += "\n  " + what; }

	// Bytes of the listener's own, of a length of chance.
	std::string own(size_t bytes = 0) {
		std::string b = "mine " + std::to_string(r());
		b.resize(bytes > 0 ? bytes : (size_t)n(20, 4000), (char)('a' + n(0, 25)));
		put_there.insert(b);
		return b;
	}

	void set_up() {
		for (int i = 1; i <= 6; ++i) shelf.rip(i, "Song", i);
		shelf.scan();
		shelf.job.workers = 1;
		if (maybe(30)) {
			theirs["Ann/One/07 Song.flac"] = own();
			tell("the listener has a 07 Song.flac there");
		}
		if (maybe(30)) {
			theirs["Car.m3u8"] = "#EXTM3U\nmine.mp3\n";
			tell("and a Car.m3u8");
		}
		for (const auto& [name, bytes] : theirs) put_bytes(shelf.card / name, bytes);
		songs = {1, 2, 3, 4, 5, 6};
		const ConvertReport first = shelf.put(songs);
		EXPECT_EQ(first.made, 6u) << all_of(first);
		// Files somebody edited, as long as they were and with the time they had.
		for (const int i : {1, 4, 5})
			if (maybe(15)) {
				const fs::path file = shelf.card / name_of(i);
				const auto time = fs::last_write_time(file);
				theirs[name_of(i)] = own(fs::file_size(file));
				put_bytes(file, theirs[name_of(i)]);
				fs::last_write_time(file, time);
				tell("the listener has their own bytes in " + name_of(i));
			}
		if (maybe(20)) {
			std::ifstream in(shelf.card / ".arietta-converted", std::ios::binary);
			std::string line, kept;
			while (std::getline(in, line))
				if (std::count(line.begin(), line.end(), '\t') < 5) kept += line + "\n";
			in.close();
			put_bytes(shelf.card / ".arietta-converted", kept);
			tell("the record is one of before");
		}
		// The library since.
		const int ring = n(1, 3);
		if (ring > 1) {
			for (int i = 1; i <= ring; ++i) shelf.lib.correct(shelf.id(i), "track", std::to_string(i % ring + 1));
			tell("a ring of " + std::to_string(ring));
		}
		if (maybe(60)) {
			shelf.rip(4, "Song", 4, "One");
			const Bytes b = song_file(14, "Song", 4);
			put_bytes(shelf.base / "Music/4.flac", std::string(b.begin(), b.end()));
			tell("4 is another recording now");
		}
		shelf.rip(7, "Song", 7);
		shelf.scan();
		if (maybe(25)) {
			fs::remove(shelf.base / "Music/3.flac");
			tell("3 is gone from the library's disk");
			if (!theirs.count(name_of(3))) last[3] = "all there is of it";
		}
		songs = {1, 2, 3, 4, 7};
		if (maybe(25)) shelf.job.options.as = EncodeAs::Wav, as_wav = true, tell("as WAV now");
		if (maybe(20)) shelf.job.replace = again = true, tell("all made again");
	}
	static std::string name_of(int i) { return "Ann/One/0" + std::to_string(i) + " Song.flac"; }
	static int music_of(int song, const fs::path& base) { return heard_in(base / "Music" / (std::to_string(song) + ".flac")); }

	// What must hold at any moment, also right after the program ended: every byte of the listener's is somewhere in
	// the folder, and the recording that is nowhere else is there.
	std::string lost(const std::map<std::string, std::string>& before_replace) const {
		std::string wrong;
		const std::map<std::string, std::string> now = all_in(shelf.card);
		for (const auto& [name, bytes] : theirs) {
			// ("Are made again" is their word for what lies under a name of the job.)
			if (again && before_replace.count(name) && !as_wav) continue;
			if (std::none_of(now.begin(), now.end(), [&](const auto& f) { return f.second == bytes; })) wrong += "\nthe listener's " + name + " is gone";
		}
		for (const auto& [song, why] : last)
			if (std::none_of(now.begin(), now.end(), [&](const auto& f) { return (f.first.ends_with(".flac") || f.first.ends_with(".wav")) && heard_in(shelf.card / f.first) == song; })) wrong += "\nsong " + std::to_string(song) + " is gone, and was " + why;
		return wrong;
	}
	// Every file that was reported made, and every line of the list, holds the music of its track.
	std::string untrue(const ConvertReport& report) {
		std::string wrong;
		std::ifstream in(shelf.card / ".arietta-converted", std::ios::binary);
		std::map<std::string, std::string> tracks;
		for (std::string line; std::getline(in, line);) {
			std::vector<std::string> f;
			for (size_t at = 0, tab; at != std::string::npos; at = tab == std::string::npos ? tab : tab + 1) tab = line.find('\t', at), f.push_back(line.substr(at, tab - at));
			if (f.size() == 6 && f[1] == "sum" && fs::exists(shelf.card / f[0]) && !theirs.count(f[0]) && !f[0].ends_with(".m3u8") && sum_of((shelf.card / f[0]).generic_string()) == f[2] && heard_in(shelf.card / f[0]) < 0)
				wrong += "\n" + f[0] + " cannot be decoded, and is said to have been made";
		}
		if (!report.playlist_file.empty()) {
			const std::vector<int> listed = shelf.listed(fs::path(report.playlist_file).filename().generic_string());
			for (size_t i = 0; i < listed.size() && listed.size() == songs.size(); ++i) {
				const int want = fs::exists(shelf.base / "Music" / (std::to_string(songs[i]) + ".flac")) ? music_of(songs[i], shelf.base) : songs[i];
				PlaylistFile list;
				read_playlist(report.playlist_file, list);
				const std::string bytes = bytes_of(list.entries[i].ref.path);
				const bool own = put_there.count(bytes) > 0;
				if (listed[i] != want && !own && !(want == 14 && listed[i] == 4)) wrong += "\nline " + std::to_string(i + 1) + " of the list (" + fs::path(list.entries[i].ref.path).lexically_relative(shelf.card).generic_string() + ") holds " + std::to_string(listed[i]) + ", not " + std::to_string(want);
			}
		}
		return wrong;
	}
	// With nothing in the way any more.
	std::string mended() {
		std::string wrong;
		ConvertReport report = shelf.put(songs);
		for (const auto& [what, why] : report.problems)
			if (why.find("its file is not there") == std::string::npos && why.find("the only one of another track") == std::string::npos) wrong += "\nafterwards: " + what + ": " + why;
		shelf.job.replace = false;
		// (What a job finds to be the listener's own has its name to itself from the next one on, and in a ring one
		// is found at a time.)
		for (int job = 0; job < 5 && (job == 0 || report.made + report.removed != 0); ++job) report = shelf.put(songs);
		if (report.made + report.removed != 0) wrong += "\nafterwards once more: " + std::to_string(report.made) + " made, " + std::to_string(report.removed) + " removed";
		for (const std::string& name : hidden_in(shelf.card)) wrong += "\n" + name + " is left";
		wrong += untrue(report);
		if (!wrong.empty()) {
			wrong += "\n" + bytes_of(shelf.card / ".arietta-converted");
			for (const auto& [name, bytes] : all_in(shelf.card)) wrong += "\n" + name + ": " + std::to_string(heard_in(shelf.card / name)) + " " + sum_of((shelf.card / name).generic_string()).substr(0, 8);
		}
		return wrong;
	}
};

// The steps of a job that is let run, for a number of one to break it at.
size_t steps_of(unsigned seed) {
	Trouble t(seed);
	t.set_up();
	size_t steps = 0;
	Watched watched([&](const char*, const std::string&) { return ++steps, 0; });
	t.shelf.put(t.songs);
	return steps;
}

std::pair<unsigned, unsigned> seeds() {
	unsigned from = 1, count = 40;
	if (const char* asked = std::getenv("ARIETTA_TEST_CONVERT_SEEDS")) std::sscanf(asked, "%u:%u", &from, &count);
	return {from, count};
}

}  // namespace

// A step of the job fails: each kind of step, for each reason a disk has.
TEST(ConvertTorture, AnyStepOnTheDiskMayFail) {
	if (!can_encode(EncodeAs::Flac) || !can_encode(EncodeAs::Wav)) GTEST_SKIP() << "this FFmpeg cannot make FLAC or WAV";
	const auto [from, count] = seeds();
	for (unsigned seed = from; seed < from + count && !::testing::Test::HasFailure(); ++seed) {
		const size_t steps = steps_of(seed);
		Trouble t(seed);
		t.set_up();
		const std::map<std::string, std::string> before = all_in(t.shelf.card);
		std::mt19937 chance(seed);
		const size_t at = 1 + chance() % std::max<size_t>(1, steps), many = chance() % 3 == 0 ? 1000000 : 1 + chance() % 3;
		const int errors[] = {ENOSPC, EIO, EROFS, EACCES, EINVAL};
		const int error = errors[chance() % 5];
		size_t step = 0;
		ConvertReport report;
		{
			Watched watched([&](const char* what, const std::string& path) {
				++step;
				if (step < at || step >= at + many) return 0;
				if (step == at) t.tell(std::string("step ") + std::to_string(step) + " of " + std::to_string(steps) + ", " + what + " " + fs::path(path).filename().generic_string() + ": " + std::strerror(error) + ", " + std::to_string(many) + " times");
				return error;
			});
			report = t.shelf.put(t.songs);
		}
		std::string wrong = t.lost(before) + t.untrue(report);
		wrong += t.mended() + t.lost(before);
		if (!wrong.empty()) ADD_FAILURE() << "seed " << seed << ":" << wrong << "\nwhat was done:" << t.story << "\n" << all_of(report);
	}
}

#ifndef _WIN32
// The program is ended at a step: a power cut, but for what the disk had not written yet.
TEST(ConvertTorture, TheProgramMayEndAtAnyStep) {
	if (!can_encode(EncodeAs::Flac) || !can_encode(EncodeAs::Wav)) GTEST_SKIP() << "this FFmpeg cannot make FLAC or WAV";
	const auto [from, count] = seeds();
	for (unsigned seed = from; seed < from + count && !::testing::Test::HasFailure(); ++seed) {
		const size_t steps = steps_of(seed);
		Trouble t(seed);
		t.set_up();
		const std::map<std::string, std::string> before = all_in(t.shelf.card);
		std::mt19937 chance(seed);
		// Once or twice: the job that puts right what the one before left may be ended as well.
		for (int times = 1 + (int)(chance() % 2); times > 0; --times) {
			const size_t at = 1 + chance() % std::max<size_t>(1, steps);
			t.tell("ended at step " + std::to_string(at) + " of " + std::to_string(steps));
			const pid_t child = ::fork();
			ASSERT_GE(child, 0);
			if (child == 0) {
				size_t step = 0;
				watch_file_steps([&](const char*, const std::string&) {
					if (++step == at) ::_exit(0);
					return 0;
				});
				t.shelf.put(t.songs);
				::_exit(0);
			}
			int status = 0;
			ASSERT_EQ(::waitpid(child, &status, 0), child);
			ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << "seed " << seed << ": the job crashed";
			if (const std::string wrong = t.lost(before); !wrong.empty()) ADD_FAILURE() << "seed " << seed << ", right after:" << wrong << "\nwhat was done:" << t.story;
		}
		const std::string wrong = t.mended() + t.lost(before);
		if (!wrong.empty()) ADD_FAILURE() << "seed " << seed << ":" << wrong << "\nwhat was done:" << t.story;
	}
}
#endif

// Another program changes the folder between any two steps: puts files under names that are about to be used, over
// ones that were made, removes and renames some, puts something in the place of a file that is being worked on.
TEST(ConvertTorture, AnotherProgramMayBeAtWorkInTheFolder) {
	if (!can_encode(EncodeAs::Flac) || !can_encode(EncodeAs::Wav)) GTEST_SKIP() << "this FFmpeg cannot make FLAC or WAV";
	const auto [from, count] = seeds();
	for (unsigned seed = from; seed < from + count && !::testing::Test::HasFailure(); ++seed) {
		const size_t steps = steps_of(seed);
		Trouble t(seed);
		t.set_up();
		const std::map<std::string, std::string> before = all_in(t.shelf.card);
		std::mt19937 chance(seed);
		std::set<size_t> at;
		for (int i = 0; i < 3; ++i) at.insert(1 + chance() % std::max<size_t>(1, steps));
		size_t step = 0;
		int put = 0;
		bool making = false;                       // (what is there when a job begins that makes all again gives way: their word)
		ConvertReport report;
		const auto gone = [&](const std::string& name) {
			// (What they remove or write over themselves is nobody's to keep.)
			std::error_code e;
			const std::string bytes = bytes_of(t.shelf.card / name);
			std::erase_if(t.theirs, [&](const auto& f) { return f.second == bytes; });
			t.last.clear();
		};
		{
			Watched watched([&](const char* what, const std::string& path) {
				making = making || std::string_view(what) == "make";
				if (!at.count(++step)) return 0;
				const Names there = seen_in(t.shelf.card);
				std::string name;
				const unsigned kind = chance() % 100;
				if (kind < 45) {
					// Under the very name this step is about, or one that will have a file soon.
					const Names likely = {"Ann/One/01 Song.flac", "Ann/One/02 Song.flac", "Ann/One/03 Song.flac", "Ann/One/04 Song.flac", "Ann/One/07 Song.flac", "Ann/One/04 Song.wav", "Ann/One/01 Song (2).flac", "Car.m3u8", "Car (2).m3u8"};
					const std::string here = fs::path(path).lexically_relative(t.shelf.card).generic_string();
					name = chance() % 2 && !here.empty() && here[0] != '.' && here.find("/.") == std::string::npos ? here : likely[chance() % likely.size()];
				} else if (kind < 75 && !there.empty()) {
					name = there[chance() % there.size()];
				} else if (kind < 88 && !there.empty()) {
					name = there[chance() % there.size()];
					gone(name);
					t.tell("step " + std::to_string(step) + " (" + what + "): they remove " + name);
					std::error_code e;
					fs::remove(t.shelf.card / name, e);
					return 0;
				} else if (!there.empty()) {
					name = there[chance() % there.size()];
					const std::string to = "Theirs/" + std::to_string(++put) + fs::path(name).extension().generic_string();
					t.tell("step " + std::to_string(step) + " (" + what + "): they move " + name + " to " + to);
					std::error_code e;
					fs::create_directories(t.shelf.card / "Theirs", e);
					fs::rename(t.shelf.card / name, t.shelf.card / to, e);
					return 0;
				}
				if (name.empty()) return 0;
				gone(name);
				// As a file manager does it: beside it, and then in its place.
				std::string bytes = t.own(chance() % 2 && fs::exists(t.shelf.card / name) ? (size_t)fs::file_size(t.shelf.card / name) : 0);
				put_bytes(t.shelf.base / "coming", bytes);
				std::error_code e;
				fs::create_directories((t.shelf.card / name).parent_path(), e);
				fs::rename(t.shelf.base / "coming", t.shelf.card / name, e);
				if (!e && (making || !t.again)) t.theirs["their " + std::to_string(++put) + " at " + name] = bytes;
				t.tell("step " + std::to_string(step) + " (" + what + " " + fs::path(path).filename().generic_string() + "): they put their own at " + name);
				return 0;
			});
			report = t.shelf.put(t.songs);
		}
		std::string wrong = t.lost(before);
		// (With "are made again" what is there when the next job begins gives way: their word.)
		t.shelf.job.replace = false;
		wrong += t.mended() + t.lost(before);
		if (!wrong.empty()) ADD_FAILURE() << "seed " << seed << ":" << wrong << "\nwhat was done:" << t.story << "\n" << all_of(report);
	}
}
