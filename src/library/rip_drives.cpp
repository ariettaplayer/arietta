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
#include "engine/file_swap.h"
#include "engine/http_lite.h"
#include "engine/version.h"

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

// An offset from AccurateRip's list of drives says so with these words first.
static const std::string kFromDriveList = "AccurateRip's drive list";

static bool whole(const std::string& text, int lo, int hi, int& out) {
	if (text.empty() || text.size() > 7 || text.find_first_not_of("-0123456789") != std::string::npos) return false;
	out = std::atoi(text.c_str());
	return out >= lo && out <= hi;
}

// Until 2026-12-24 one disc was enough to settle a drive's offset, against the drive list too, and that
// disc may have been another pressing. An offset kept that way is looked for again: from the list's
// where it named another, else from the one that was found.
static void doubt_what_one_disc_said(DriveTraits& t) {
	if (!t.offset_known || t.offset_from.rfind("found on an earlier disc by AccurateRip", 0) != 0) return;
	const std::string list = "; the drive list says ";
	const size_t at = t.offset_from.find(list);
	if (at == std::string::npos) {
		t.offset_known = false;
		return;
	}
	int listed = 0;
	if (!whole(t.offset_from.substr(at + list.size()), -6000, 6000, listed)) return;   // "the same"
	t.offset = listed;
	t.offset_known = false;
	t.offset_from = kFromDriveList;
}

// The offsets discs may have shown, none settled yet: "met=" and for each disc its ids, ":" and the
// offsets, ";" between two of them. The last field of a record that has it; an older Arietta reads none
// that far behind.
static const std::string kMet = "met=";
static void read_met(const std::string& field, DriveTraits& t) {
	if (field.rfind(kMet, 0) != 0) return;
	std::stringstream discs(field.substr(kMet.size()));
	std::string disc, one;
	while (std::getline(discs, disc, ';')) {
		const size_t colon = disc.find(':');
		if (colon == std::string::npos) continue;
		DriveTraits::Met m{disc.substr(0, colon), {}};
		std::stringstream offsets(disc.substr(colon + 1));
		int offset = 0;
		while (std::getline(offsets, one, ','))
			if (whole(one, -6000, 6000, offset)) m.offsets.push_back(offset);
		if (!m.offsets.empty()) t.met.push_back(std::move(m));
	}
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
		DriveTraits t;
		if (!whole(f[1], -6000, 6000, t.offset)) return false;
		t.offset_known = f[2] == "1";
		t.offset_from = as_kept(f[3]);
		doubt_what_one_disc_said(t);
		t.offset_listed = !t.offset_known && t.offset_from.rfind(kFromDriveList, 0) == 0;
		if (!t.offset_known && f.size() > 9) read_met(f.back(), t);
		t.caches = f[4] == "1";
		if (!whole(f[5], 0, 100000, t.cache_sectors)) return false;
		t.c2 = f[6] == "1";
		// ("1" and "no"; "0" is what was kept before 2026-12-24, also where a data track had been in the
		// way, and what is not known yet. An older Arietta reads all but "1" as no.)
		t.before_zero = f[7] == "1";
		t.past_end = f[8] == "1";
		t.before_zero_sure = t.before_zero || f[7] == "no";
		t.past_end_sure = t.past_end || f[8] == "no";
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
	        std::to_string(t.cache_sectors) + "\t" + (t.c2 ? "1" : "0") + "\t" + (t.before_zero ? "1" : t.before_zero_sure ? "no" : "0") + "\t" +
	        (t.past_end ? "1" : t.past_end_sure ? "no" : "0");
	// Changed while a disc was read: that may have been the disc's doing, so the next rip tries it anew.
	if (t.tried && t.changes.empty()) {
		std::string words = t.tried_words;
		for (char& c : words)
			if (c == '\t' || c == '\n' || c == '\r') c = ' ';
		kept += "\t" + std::to_string((int)t.way.by) + "\t" + std::to_string(t.way.c2) + "\t" + std::to_string(t.way.sectors) + "\t" + (t.way.q_first ? "1" : "0") + "\t" + (t.q ? "1" : "0") +
		        "\t" + std::to_string((int)(std::min(t.pace, 999.0) * 10 + 0.5)) + "\t" + (words.empty() ? "-" : words) + "\t" + (t.q_slow ? "1" : "0");
	}
	if (!t.offset_known && !t.met.empty()) {
		kept += "\t" + kMet;
		for (size_t k = 0; k < t.met.size(); ++k) {
			kept += (k ? ";" : "") + t.met[k].disc + ":";
			for (size_t i = 0; i < t.met[k].offsets.size(); ++i) kept += (i ? "," : "") + std::to_string(t.met[k].offsets[i]);
		}
	}
	kept += "\n";
	std::error_code e;
	fs::create_directories(fs::path(memory).parent_path(), e);
	const std::unique_ptr<WorkingFile> work = WorkingFile::make(working_copy_name(memory), nullptr);
	if (!work || std::fwrite(kept.data(), 1, kept.size(), work->file()) != kept.size() || !work->leave()) return;
	fs::rename(work->name(), memory, e);
	if (e) fs::remove(work->name(), e);
}

DriveTraits prepare_drive(RipDrive& drive, const std::string& memory, const RipFetch& fetch, std::string* how, const std::function<void()>& told, const std::function<bool()>& stop) {
	DriveTraits t;
	const auto try_it = [&] {
		if (drive.identity().model == "a disc image") return;
		if (told) told();
		const Audition a = audition(drive, stop);
		for (const auto& [lsn, gave] : a.slow) t.slow_gave[lsn] |= gave;
		if (!a.sure) return;                       // no two readings alike anywhere it was tried: the next disc may do
		t.way = a.way;
		t.q = a.q;
		t.q_slow = a.q_slow;
		t.pace = a.pace;
		t.tried_words = a.words();
		t.c2 = a.way.c2 > 0;
		t.tried = true;
	};
	const auto stopped = [&] { return stop && stop(); };
	std::string words;
	// The offset AccurateRip's list of drives has for it, to be found on a disc AccurateRip knows; meanwhile the list's.
	const auto look_in_the_list = [&] {
		std::string list, why;
		int offset = 0, submissions = 0;
		if (!fetch(kDriveOffsetsUrl, list, why)) {
			words += "; AccurateRip's drive list could not be had";
			return;
		}
		if (!drive_offset_listed(list, drive.identity(), offset, &submissions)) {
			words += "; the drive is not in AccurateRip's drive list";
			return;
		}
		t.offset = offset;
		t.offset_known = false;
		t.offset_listed = true;
		t.offset_from = kFromDriveList + " (" + std::to_string(submissions) + (submissions == 1 ? " rip" : " rips") + ")";
		words += "; offset from AccurateRip's drive list";
	};
	if (!memory.empty() && recall_drive(memory, drive.identity(), t)) {
		if (!t.tried) try_it();                    // (kept by an Arietta that did not)
		drive.set_way(t.way);                      // (what follows is asked in the way it is read by: it may refuse any other)
		// A size that was never measured but taken in the middle of a rip, where the drive answered too soon (0.6.2 did
		// so wrongly over a scratch): measured now. What is measured is a power of two.
		if (t.caches && t.cache_sectors > 0 && (t.cache_sectors & (t.cache_sectors - 1)) != 0) {
			bool caches = true;
			int sectors = 0;
			if (measure_cache(drive, caches, sectors, stop, &t.slow_gave)) {
				t.caches = caches;
				t.cache_sectors = sectors;
			}
		}
		if (drive.identity().model != "a disc image") examine_edges(drive, t, stop);   // (what a data track kept from being found out)
		words = "as found at an earlier rip";
		// Its offset not settled, and the list not seen (the rip before was made without the databases, or by an Arietta
		// that kept what one disc said): one disc alone does not tell it from another pressing's.
		if (fetch && !t.offset_known && !t.offset_listed && !stopped()) look_in_the_list();
		if (how) *how = words;
		return t;
	}
	try_it();
	if (stopped()) return t;                       // given up: nothing more is asked of the drive or the web
	const bool pointers = t.c2;
	examine_drive(drive, t, stop);
	if (t.tried) t.c2 = pointers;
	if (drive.identity().model == "a disc image") {        // (it has no memory to be emptied)
		t.caches = false;
	}
	if (!t.examined) return t;
	words = "examined now";
	if (fetch) look_in_the_list();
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
