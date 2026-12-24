// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/rip_drives.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "engine/drive_audition.h"
#include "engine/http_lite.h"
#include "engine/version.h"
#include "library/file_swap.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

// Small letters, one space between words, none at the ends.
std::string plain(const std::string& s) {
	std::string out;
	for (const char c : s) {
		if (std::isspace((unsigned char)c)) {
			if (!out.empty() && out.back() != ' ') out += ' ';
		} else out += (char)std::tolower((unsigned char)c);
	}
	while (!out.empty() && out.back() == ' ') out.pop_back();
	return out;
}

std::string line_of(const DriveIdentity& drive) {
	std::string name = plain(drive.vendor) + "|" + plain(drive.model) + "|" + plain(drive.revision);
	for (char& c : name)
		if (c == '\t' || c == '\n' || c == '\r') c = ' ';
	return name;
}

}  // namespace

bool drive_offset_listed(const std::string& list, const DriveIdentity& drive, int& offset, int* submissions) {
	constexpr size_t kRecord = 69;
	if (list.empty() || list.size() % kRecord != 0) return false;
	const std::string vendor = plain(drive.vendor), model = plain(drive.model);
	if (model.empty()) return false;
	int best = -1;
	for (size_t at = 0; at + kRecord <= list.size(); at += kRecord) {
		const uint8_t* r = (const uint8_t*)list.data() + at;
		std::string name((const char*)r + 2, 33);
		name = name.substr(0, name.find('\0'));
		const size_t dash = name.find("- ");
		if (dash == std::string::npos) continue;
		if (plain(name.substr(0, dash)) != vendor || plain(name.substr(dash + 2)) != model) continue;
		const int count = r[35];
		if (count > best) {
			best = count;
			offset = (int16_t)(r[0] | r[1] << 8);
		}
	}
	if (best < 0) return false;
	if (submissions) *submissions = best;
	return true;
}

std::string drive_memory_path(const std::string& library_path) {
	return (fs::path(library_path).parent_path() / "drives.txt").generic_string();
}

// What a later rip says of an offset found on the disc of an earlier one (records kept before
// this said "found on this disc", and every later rip's log repeated it of its own disc).
static std::string as_kept(std::string from) {
	const std::string here = "found on this disc", there = "found on an earlier disc";
	if (from.rfind(here, 0) == 0) from.replace(0, here.size(), there);
	return from;
}

bool recall_drive(const std::string& memory, const DriveIdentity& drive, DriveTraits& traits) {
	if (plain(drive.vendor).empty()) return false;     // a disc image, or a drive that does not say what it is
	std::ifstream in(memory, std::ios::binary);
	const std::string key = line_of(drive);
	std::string line;
	while (std::getline(in, line)) {
		std::vector<std::string> f;
		std::stringstream s(line);
		std::string part;
		while (std::getline(s, part, '\t')) f.push_back(part);
		if (f.size() < 9 || f[0] != key) continue;
		auto whole = [](const std::string& text, int lo, int hi, int& out) {
			if (text.empty() || text.size() > 7 || text.find_first_not_of("-0123456789") != std::string::npos) return false;
			out = std::atoi(text.c_str());
			return out >= lo && out <= hi;
		};
		DriveTraits t;
		if (!whole(f[1], -6000, 6000, t.offset)) return false;
		t.offset_known = f[2] == "1";
		t.offset_from = as_kept(f[3]);
		t.caches = f[4] == "1";
		if (!whole(f[5], 0, 100000, t.cache_sectors)) return false;
		t.c2 = f[6] == "1";
		t.before_zero = f[7] == "1";
		t.past_end = f[8] == "1";
		// The way it is read (since 2026-12-23); a record without it, or one that does not make
		// sense, has the drive tried again (the last field is what the Q costs; without it the drive
		// was timed wrongly). An older Arietta reads the fields before and no more.
		int by = 0, c2 = 0, sectors = 0, pace = 0;
		if (f.size() >= 17 && whole(f[9], 0, 2, by) && whole(f[10], 0, 296, c2) && (c2 == 0 || c2 == 294 || c2 == 296) && whole(f[11], 1, 24, sectors) && whole(f[14], 0, 100000, pace)) {
			t.way = {(ReadWay::By)by, c2, sectors, f[12] == "1"};
			t.q = f[13] == "1";
			t.pace = pace / 10.0;
			t.tried_words = f[15];
			t.q_slow = f[16] == "1";
			t.tried = true;
			t.c2 = c2 > 0;
		}
		t.examined = true;
		traits = t;
		return true;
	}
	return false;
}

void remember_drive(const std::string& memory, const DriveIdentity& drive, const DriveTraits& t) {
	// (What was not found out to its end is not known: the next rip begins anew.)
	if (plain(drive.vendor).empty() || !t.examined) return;
	const std::string key = line_of(drive);
	std::string kept;
	{
		std::ifstream in(memory, std::ios::binary);
		std::string line;
		while (std::getline(in, line))
			if (line.rfind(key + "\t", 0) != 0 && !line.empty()) kept += line + "\n";
	}
	std::string from = as_kept(t.offset_from);
	for (char& c : from)
		if (c == '\t' || c == '\n' || c == '\r') c = ' ';
	kept += key + "\t" + std::to_string(t.offset) + "\t" + (t.offset_known ? "1" : "0") + "\t" + from + "\t" + (t.caches ? "1" : "0") + "\t" +
	        std::to_string(t.cache_sectors) + "\t" + (t.c2 ? "1" : "0") + "\t" + (t.before_zero ? "1" : "0") + "\t" + (t.past_end ? "1" : "0");
	// Changed while a disc was read: that may have been the disc's doing, so the next rip tries it anew.
	if (t.tried && t.changes.empty()) {
		std::string words = t.tried_words;
		for (char& c : words)
			if (c == '\t' || c == '\n' || c == '\r') c = ' ';
		kept += "\t" + std::to_string((int)t.way.by) + "\t" + std::to_string(t.way.c2) + "\t" + std::to_string(t.way.sectors) + "\t" + (t.way.q_first ? "1" : "0") + "\t" + (t.q ? "1" : "0") +
		        "\t" + std::to_string((int)(std::min(t.pace, 999.0) * 10 + 0.5)) + "\t" + (words.empty() ? "-" : words) + "\t" + (t.q_slow ? "1" : "0");
	}
	kept += "\n";
	std::error_code e;
	fs::create_directories(fs::path(memory).parent_path(), e);
	const std::string work = working_copy_name(memory);
	{
		std::ofstream out(work, std::ios::binary | std::ios::trunc);
		out << kept;
		if (!out) return;
	}
	fs::rename(work, memory, e);
	if (e) fs::remove(work, e);
}

DriveTraits prepare_drive(RipDrive& drive, const std::string& memory, const RipFetch& fetch, std::string* how, const std::function<void()>& told, const std::function<bool()>& stop) {
	DriveTraits t;
	const auto try_it = [&] {
		if (drive.identity().model == "a disc image") return;
		if (told) told();
		const Audition a = audition(drive, stop);
		if (!a.sure) return;                       // no two readings alike anywhere it was tried: the next disc may do
		t.way = a.way;
		t.q = a.q;
		t.q_slow = a.q_slow;
		t.pace = a.pace;
		t.tried_words = a.words();
		t.c2 = a.way.c2 > 0;
		t.tried = true;
	};
	if (!memory.empty() && recall_drive(memory, drive.identity(), t)) {
		if (!t.tried) try_it();                    // (kept by an Arietta that did not)
		// A size that was never measured but taken in the middle of a rip, where the drive answered too soon (0.6.2 did
		// so wrongly over a scratch): measured now. What is measured is a power of two.
		if (t.caches && t.cache_sectors > 0 && (t.cache_sectors & (t.cache_sectors - 1)) != 0) {
			bool caches = true;
			int sectors = 0;
			if (measure_cache(drive, caches, sectors, stop)) {
				t.caches = caches;
				t.cache_sectors = sectors;
			}
		}
		drive.set_way(t.way);
		if (how) *how = "as found at an earlier rip";
		return t;
	}
	const auto stopped = [&] { return stop && stop(); };
	try_it();
	if (stopped()) return t;                       // given up: nothing more is asked of the drive or the web
	const bool pointers = t.c2;
	examine_drive(drive, t, stop);
	if (t.tried) t.c2 = pointers;
	if (drive.identity().model == "a disc image") {        // (it has no memory to be emptied)
		t.caches = false;
		t.emptied = true;
	}
	if (!t.examined) return t;
	std::string words = "examined now";
	if (fetch) {
		std::string list, why;
		int offset = 0, submissions = 0;
		if (fetch(kDriveOffsetsUrl, list, why) && drive_offset_listed(list, drive.identity(), offset, &submissions)) {
			t.offset = offset;
			t.offset_known = false;     // to be found on a disc AccurateRip knows; meanwhile the list's
			t.offset_from = "AccurateRip's drive list (" + std::to_string(submissions) + (submissions == 1 ? " rip" : " rips") + ")";
			words += "; offset from AccurateRip's drive list";
		} else words += "; the drive is not in AccurateRip's drive list";
	}
	if (how) *how = words;
	return t;
}

RipFetch plain_fetch(int timeout_ms) {
	return [timeout_ms](const std::string& url, std::string& body, std::string& why) {
		HttpAnswer answer;
		std::string error;
		if (!http_ask("GET", url, {{"User-Agent", "Arietta/" + arietta_release()}, {"Accept", "*/*"}}, "", answer, timeout_ms, &error)) {
			why = error.empty() ? "no answer" : error;
			return false;
		}
		if (answer.status != 200) {
			why = std::to_string(answer.status);
			return false;
		}
		body = std::move(answer.body);
		return true;
	};
}

}  // namespace arietta
