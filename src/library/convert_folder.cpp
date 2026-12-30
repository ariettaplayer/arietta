// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/convert_folder.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "engine/encoder.h"
#include "engine/file_seek.h"
#include "engine/sha256.h"
#include "library/text.h"
#include "library/walk.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

constexpr const char* kRecord = ".arietta-converted";
constexpr const char* kRecordHead = "arietta-converted 1";
constexpr const char* kFrom = "from";             // marks a file's second line, with its origin
constexpr const char* kSum = "sum";               // and its third, with the sum of its bytes
constexpr const char* kNotes = ".arietta-converting";
constexpr const char* kNotesHead = "arietta-converting 1";
constexpr const char* kLeftAsItIs = ", and is left as it is";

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

// Only what the converter makes, whatever the record says.
bool of_our_kinds(const std::string& rel) {
	return rel.ends_with(".m3u8") || std::any_of(encode_kinds().begin(), encode_kinds().end(), [&](const EncodeKind& kind) { return rel.ends_with(kind.ending); });
}

fs::file_type kind_of(const std::string& path) {
	std::error_code e;
	return fs::symlink_status(path, e).type();
}
bool is_there(const std::string& path) { return kind_of(path) != fs::file_type::not_found && kind_of(path) != fs::file_type::none; }

std::string figures_of(std::string_view text) {
	uint64_t hash = 14695981039346656037ull;          // FNV-1a
	for (const unsigned char c : text) hash = (hash ^ c) * 1099511628211ull;
	char out[24];
	std::snprintf(out, sizeof out, "%016llx", (unsigned long long)hash);
	return out;
}

// What the record says of a file, in lines an Arietta before 1.0.0 passes over where it does not know them.
std::string lines_of(const std::string& rel, const Made& made) {
	const std::string name = escaped(rel);
	std::string owners;
	for (const std::string& owner : made.owners) owners += (owners.empty() ? "" : ",") + escaped(owner);
	std::string text = name + "\t" + made.key + "\t" + std::to_string(made.size) + "\t" + owners + "\n";
	if (const Origin& o = made.origin; o.known()) text += name + "\t" + kFrom + "\t" + o.track + "\t" + o.place + "\t" + o.music + "\n";
	if (made.proven()) text += name + "\t" + kSum + "\t" + made.sum + "\t\t\t\n";
	return text;
}

void take_line(Record& record, std::string_view line) {
	const std::vector<std::string_view> f = split(line, '\t');
	if (f.size() < 4) return;
	const std::string rel = unescaped(f[0]);
	if (f.size() > 4) {
		const auto made = record.find(rel);
		if (made == record.end()) return;
		if (f.size() == 5 && f[1] == kFrom) made->second.origin = {std::string(f[2]), std::string(f[3]), std::string(f[4])};
		if (f.size() == 6 && f[1] == kSum) made->second.sum = std::string(f[2]);
		return;
	}
	Made made;
	made.key = std::string(f[1]);
	const auto [end, fault] = std::from_chars(f[2].data(), f[2].data() + f[2].size(), made.size);
	if (fault != std::errc() || end != f[2].data() + f[2].size() || made.key.empty() || !inside_path(rel) || !of_our_kinds(rel)) return;
	for (const std::string_view owner : split(f[3], ','))
		if (!owner.empty()) made.owners.insert(unescaped(owner));
	record[rel] = std::move(made);
}

std::string text_in(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), {});
}

// What is noted before nothing was done yet is worth nothing: no bytes, or those a power cut leaves instead of them.
bool says_nothing(const std::string& text) { return text.find_first_not_of('\0') == std::string::npos; }

// Whether a file that is out of the way is the one that may go. It may be that nobody can tell now, and then nothing
// is done with it until somebody can.
enum class Is { It, Another, Unknown };
Is is_it(const std::string& path, const std::string& was) {
	if (was.empty() || was == kKept) return Is::Another;
	const std::string now = was.starts_with('=') ? ConvertFolder::seen(path) : sum_of(path);
	return now.empty() ? Is::Unknown : now == was ? Is::It : Is::Another;
}

}  // namespace

void Made::not_ours() {
	size = (uint64_t)-1;               // no file's
	sum.clear();
}

bool is_a_file(const std::string& path) {
	std::error_code e;
	return !is_a_link(path) && fs::is_regular_file(path, e);
}

bool stays_inside(const std::string& folder, const std::string& rel) {
	std::string home, real;
	std::error_code e;
	if (!real_place(folder, home)) return !fs::exists(fs::symlink_status(folder, e));      // (made with the first file)
	for (fs::path dir = fs::path(rel).parent_path(); !dir.empty(); dir = dir.parent_path()) {
		if (fs::symlink_status(fs::path(folder) / dir, e).type() == fs::file_type::not_found) continue;
		return real_place(fs::path(folder) / dir, real) && lies_within(real, home == "/" ? std::string() : home);
	}
	return true;
}

std::pair<std::string, int> without_number(const std::string& rel) {
	const size_t dot = rel.rfind('.'), open = rel.rfind(" (", dot);
	int n = 0;
	if (dot == std::string::npos || open == std::string::npos || dot < open + 4 || rel[dot - 1] != ')') return {rel, 1};
	const auto [end, fault] = std::from_chars(rel.data() + open + 2, rel.data() + dot - 1, n);
	if (fault != std::errc() || end != rel.data() + dot - 1 || n < 2) return {rel, 1};
	return {rel.substr(0, open) + rel.substr(dot), n};
}

std::string with_number(const std::string& rel, int n) {
	const size_t dot = rel.rfind('.');
	return n < 2 ? rel : rel.substr(0, dot) + " (" + std::to_string(n) + ")" + (dot == std::string::npos ? "" : rel.substr(dot));
}

std::string ConvertFolder::at(const std::string& rel) const { return (fs::path(folder_) / rel).generic_string(); }

bool ConvertFolder::as_made(const std::string& rel, const Made& made) const {
	std::error_code e;
	return made.proven() && stays_inside(folder_, rel) && is_a_file(at(rel)) && fs::file_size(at(rel), e) == made.size && !e && sum_of(at(rel)) == made.sum;
}

std::string ConvertFolder::seen(const std::string& path) {
	FileMark mark;
	if (file_step("look", path) != 0 || !is_a_file(path) || !mark_of(path, mark)) return {};
	std::FILE* file = std::fopen(path.c_str(), "rb");
	if (!file) return {};
	constexpr uint64_t kPiece = 128 * 1024;
	std::vector<char> piece(kPiece);
	Sha256 sum;
	bool ok = true;
	for (const uint64_t from : {(uint64_t)0, mark.size / 2, mark.size - std::min(mark.size, kPiece)}) {
		const size_t want = (size_t)std::min(kPiece, mark.size - from);
		ok = ok && seek_to(file, from) && std::fread(piece.data(), 1, want, file) == want;
		sum.add(piece.data(), want);
	}
	std::fclose(file);
	if (!ok) return {};
	const Digest d = sum.done();
	return "=" + std::to_string(mark.size) + ":" + std::to_string(mark.written) + ":" + hex(d.data(), d.size());
}

// --- The record -------------------------------------------------------------------------------------

// (A record that cannot be read was taken for none and written over, and nobody knew the files any more.)
bool ConvertFolder::read_record(std::string& refused) {
	record.clear();
	record_text_.clear();
	record_sum_.clear();
	std::error_code e;
	const fs::path file = fs::path(folder_) / kRecord;
	const auto no = [&](const std::string& why) {
		refused = "the folder's record of what was made in it (" + std::string(kRecord) + ") " + why + ": nothing was made or removed";
		return false;
	};
	const fs::file_type type = fs::symlink_status(file, e).type();
	if (type == fs::file_type::not_found) return true;
	if (!is_a_file(file.generic_string())) return no(type == fs::file_type::none ? "cannot be looked at" : "is no file");
	const std::string text = text_in(file.generic_string());
	if (text.size() != fs::file_size(file, e) || e) return no("cannot be read");
	record_sum_ = sum_of(file.generic_string());
	if (record_sum_.empty()) return no("cannot be read");
	if (text.empty()) return true;                 // (what a power cut leaves of one)
	record_text_ = text;
	const std::vector<std::string_view> lines = split(record_text_, '\n');
	if (lines[0] != kRecordHead) return no("is not one this Arietta can read");
	for (size_t i = 1; i < lines.size(); ++i) take_line(record, lines[i]);
	return true;
}

// --- The notes --------------------------------------------------------------------------------------
//
//   work <file>                                    a file that is about to be made
//   put <file> <its working name> <the name for what is there> <what may be there>, and behind "+" the record's lines for it
//   go <file> <the name it gets> <what may be there>
//   ready <figures of these lines>                 on the disk before the first of them is done
//   done | undone

namespace {
constexpr const char* kWork = "work\t";
}

bool ConvertFolder::read_notes(const std::string& text, std::vector<Group>& groups, std::vector<std::string>& works, size_t& good) {
	good = 0;
	Group group;
	Record lines;
	size_t begins = 0;                             // where the group does
	bool head = false;
	for (size_t at = 0, end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
		const std::string_view line(text.data() + at, end - at);
		if (!head) {
			if (line != kNotesHead) return false;
			head = true;
			good = begins = end + 1;
			continue;
		}
		const std::vector<std::string_view> f = split(line, '\t');
		if (line.starts_with(kWork) && f.size() == 2) {
			works.push_back(unescaped(f[1]));
		} else if ((f[0] == "put" && f.size() == 5) || (f[0] == "go" && f.size() == 4)) {
			Move m;
			const std::string rel = unescaped(f[1]);
			const auto beside = [&](std::string_view name) { return (fs::path(rel).parent_path() / unescaped(name)).generic_string(); };
			m.rel = rel;
			if (f[0] == "put") m.work = beside(f[2]);
			m.aside = beside(f[f.size() - 2]);
			m.was = std::string(f.back());
			// (Only what this program would have written: the card is anybody's to write on.)
			if (!inside_path(rel) || !(rel == kRecord || of_our_kinds(rel)) || !is_aside_name(m.aside, rel) || (!m.work.empty() && !is_working_copy_name(m.work, rel))) break;
			group.moves.push_back(std::move(m));
			continue;
		} else if (line.starts_with('+') && !group.moves.empty()) {
			take_line(lines, line.substr(1));
			if (group.moves.back().rel == kRecord && split(line, '\t').size() == 3) group.moves.back().made.sum = std::string(split(line, '\t')[2]);
			continue;
		} else if (f[0] == "ready" && f.size() == 2) {
			if (figures_of(std::string_view(text).substr(begins, at - begins)) != f[1]) break;
			for (Move& m : group.moves)
				if (const auto made = lines.find(m.rel); made != lines.end()) m.made = made->second;
			groups.push_back(std::move(group));
			group = {};
			lines.clear();
		} else if ((line == "done" || line == "undone") && !groups.empty() && group.moves.empty()) {
			groups.back().state = line == "done" ? Group::Done : Group::Undone;
		} else {
			break;
		}
		good = begins = end + 1;
	}
	// (Not a line to its end: the beginning of ours, which a power cut left, or somebody's own file of that name.)
	return head || std::string_view(kNotesHead).starts_with(text);
}

bool ConvertFolder::note(const std::string& text, bool flush, std::string& why) {
	if (!lock_) return why = "the folder is not open", false;
	const std::string all = noted_ == 0 ? std::string(kNotesHead) + "\n" + text : text;
	errno = file_step("write", at(kNotes));
	if (errno == 0 && seek_to(lock_->file(), noted_) && std::fwrite(all.data(), 1, all.size(), lock_->file()) == all.size() && (!flush || lock_->flush())) {
		if (noted_ == 0) flush_to_disk(folder_);
		noted_ += all.size();
		return true;
	}
	why = std::string("what is about to be done could not be noted in the folder: ") + (errno != 0 ? std::strerror(errno) : "is the disk full?");
	cut_to(lock_->file(), noted_);
	return false;
}

bool ConvertFolder::names_work(const std::vector<std::string>& works, std::string& why) {
	std::string text;
	for (const std::string& work : works) text += kWork + escaped(fs::path(work).lexically_relative(folder_).generic_string()) + "\n";
	return text.empty() || note(text, true, why);
}

bool ConvertFolder::begin(std::vector<Move>& moves, std::string& why) {
	if (!stuck_.empty()) return why = stuck_, false;
	std::string text;
	for (Move& m : moves) {
		m.aside = aside_name(m.rel);
		text += (m.work.empty() ? "go\t" : "put\t") + escaped(m.rel) + "\t";
		if (!m.work.empty()) text += escaped(fs::path(m.work).filename().generic_string()) + "\t";
		text += escaped(fs::path(m.aside).filename().generic_string()) + "\t" + m.was + "\n";
		if (m.work.empty()) continue;
		if (m.rel == kRecord) text += "+\t\t" + m.made.sum + "\n";
		else {
			// (Kept by name: before GCC 15 what a loop's range was made from was gone while the loop ran, and garbage was noted.)
			const std::string said = lines_of(m.rel, m.made);
			for (const std::string_view line : split(said, '\n'))
				if (!line.empty()) text += "+" + std::string(line) + "\n";
		}
	}
	return note(text + "ready\t" + figures_of(text) + "\n", true, why);
}

// --- What is done ----------------------------------------------------------------------------------

// What is there gets out of the way and is looked at.
bool ConvertFolder::to_aside(Move& m, Answer& a) {
	const auto no = [&](Answer::Kind kind, const std::string& why) {
		a.kind = kind;
		a.why = why;
		return false;
	};
	const std::string path = at(m.rel);
	if (!stays_inside(folder_, m.rel)) return no(Answer::Failed, "its folder there is a link that leads out of the folder chosen by now");
	if (!is_there(path)) return m.was.clear(), true;
	if (m.was.empty()) return no(Answer::Taken, std::string("another file has come to its place meanwhile, which is left as it is"));
	if (!is_a_file(path)) return no(Answer::Changed, "what is there is no file");
	std::string why;
	if (take_free_place(path, at(m.aside), &why) != Placed::Yes) return !is_there(path) || no(Answer::Failed, "what is there could not be moved out of the way (" + why + ")");
	const Is it = m.was == kKept ? Is::It : is_it(at(m.aside), m.was);
	if (it == Is::It) return true;
	if (it == Is::Unknown) return no(Answer::Failed, "what is there cannot be read");
	return no(Answer::Changed, std::string(m.was.starts_with('=') ? "the file there was changed meanwhile" : "the file there is not the one made here any more") + kLeftAsItIs);
}

bool ConvertFolder::to_place(Move& m, Answer& a) {
	const std::string path = at(m.rel);
	std::string why;
	FileMark was, is;
	mark_of(at(m.work), was);
	switch (take_free_place(at(m.work), path, &why)) {
	case Placed::Yes:
		if (sum_of(path) == m.made.sum) return true;
		if (mark_of(path, is) && is.id == was.id) {
			// What was under the hidden name was not it, and is there again for whoever put it there.
			take_free_place(path, at(m.work), nullptr);
			if (mark_of(at(m.work), is) && is.id != was.id) back(m.work, m.rel, {});       // (another by now, in that moment)
			a.kind = Answer::Failed;
			a.why = "the new file cannot be read back as it was written (a failing disk, or another program)";
			return false;
		}
		[[fallthrough]];                       // (put there in the moment since)
	case Placed::Taken:
		a.kind = Answer::Taken;
		a.why = "another file has come to its place meanwhile, which is left as it is";
		return false;
	case Placed::No: break;
	}
	a.kind = Answer::Failed;
	a.why = why;
	return false;
}

// To the name it had, or to that with a number behind it where another has come there (or `beside`: always).
bool ConvertFolder::back(const std::string& aside, const std::string& rel, const std::string& was, bool beside) {
	const std::string first = rel == kRecord ? rel + ".txt" : without_number(rel).first;
	for (int n = beside ? 2 : 1; n < 10000; ++n) {
		const std::string name = n == 1 ? rel : with_number(first, n);
		if (n > 1 && spoken_for.count(fold(name))) continue;
		const Placed placed = take_free_place(at(aside), at(name), nullptr);
		if (placed == Placed::No) return false;
		if (placed == Placed::Taken) continue;
		if (n == 1) return true;
		notes.push_back(rel + (was == kKept ? ": an Arietta before 1.0.0 made the file that was there, and nothing shows whether it was changed since: it is \"" : ": another file has come to its place, so the one that was there is \"") +
		                fs::path(name).filename().generic_string() + "\" beside it now");
		if (const auto made = record.find(rel); made != record.end() && made->second.proven() && made->second.sum == was) record[name] = made->second;
		return true;
	}
	return false;
}

// As it was before: the new files under their working names, what was there at its place.
bool ConvertFolder::undo(const std::vector<Move>& moves, bool earlier_job) {
	bool ok = true;
	std::error_code e;
	for (auto m = moves.rbegin(); m != moves.rend(); ++m) {
		if (earlier_job && !stays_inside(folder_, m->rel)) continue;
		const std::string path = at(m->rel), aside = at(m->aside);
		const bool displaced = is_there(aside);
		if (!m->work.empty() && !is_there(at(m->work)) && (displaced || m->was.empty()) && is_a_file(path)) {
			const Is it = is_it(path, m->made.sum);
			if (it == Is::Unknown || (it == Is::It && take_free_place(path, at(m->work), nullptr) != Placed::Yes)) {
				ok = false;                // (then nothing else can have its place either)
				continue;
			}
			if (it == Is::It && is_it(at(m->work), m->made.sum) == Is::Another) ok = back(m->work, m->rel, {}) && ok;      // (another by then: moved, and then looked at)
		}
		// (What a job kept a name with when it was broken off: take_free_place.)
		if (earlier_job && !m->work.empty() && is_there(at(m->work)) && is_a_file(path) && fs::file_size(path, e) == 0 && !e) remove_file(path);
		if (displaced) ok = back(m->aside, m->rel, m->was) && ok;
	}
	return ok;
}

// All of it is in its place: what was there goes.
void ConvertFolder::finish(const std::vector<Move>& moves) {
	for (const Move& m : moves) {
		if (!stays_inside(folder_, m.rel)) continue;
		if (!m.work.empty()) discard(at(m.work), m.made.sum);     // (of a job broken off that made the very same file again)
		if (!is_there(at(m.aside))) continue;
		const Is it = is_it(at(m.aside), m.was);
		if (it == Is::Unknown || (it == Is::It ? !remove_file(at(m.aside)) : !back(m.aside, m.rel, m.was, true))) unfinished_ = true;
	}
}

void ConvertFolder::now_made(const std::vector<Move>& moves) {
	for (const Move& m : moves)
		if (m.rel != kRecord && !m.work.empty()) record[m.rel] = m.made;
}

// Asked before anything goes that a new file is there for: that it is there is on the disk.
void ConvertFolder::flush_folders() {
	std::set<std::string> folders;
	for (const std::string& rel : changed_)
		for (fs::path dir = rel; !dir.empty(); dir = dir.parent_path()) folders.insert(at(dir.generic_string()));
	for (const std::string& folder : folders) flush_to_disk(folder);
	if (!changed_.empty()) flush_to_disk(folder_);
	changed_.clear();
}

ConvertFolder::Answer ConvertFolder::put(const std::vector<Step>& steps) {
	Answer a;
	std::vector<Move> moves;
	for (const Step& s : steps) moves.push_back({s.rel, fs::path(s.work).lexically_relative(folder_).generic_string(), {}, is_there(at(s.rel)) ? s.was : std::string(), s.made});
	if (!begin(moves, a.why)) {
		a.kind = Answer::Failed;
		return a;
	}
	const auto all = [&](auto what) {
		for (a.which = 0; a.which < moves.size(); ++a.which)
			if (!(this->*what)(moves[a.which], a)) return false;
		return true;
	};
	std::string ignored;
	if (all(&ConvertFolder::to_aside) && all(&ConvertFolder::to_place)) {
		for (const Move& m : moves) changed_.insert(fs::path(m.rel).parent_path().generic_string());
		if (std::any_of(moves.begin(), moves.end(), [&](const Move& m) { return is_there(at(m.aside)); })) flush_folders();
		note("done\n", false, ignored);        // (where this is not noted, the next job sees that all of it is there)
		now_made(moves);
		finish(moves);
		return a;
	}
	if (undo(moves, false)) note("undone\n", false, ignored);
	else stuck_ = "a file could not be put back to its place in the folder; that is done when the folder is next written into";
	return a;
}

bool ConvertFolder::write(const std::string& text, Step& step, std::string& why) {
	const std::string work = working_copy_name(at(step.rel));
	if (std::string ignored; !note(kWork + escaped(fs::path(work).lexically_relative(folder_).generic_string()) + "\n", false, ignored)) return why = ignored, false;
	const std::unique_ptr<WorkingFile> file = WorkingFile::make(work, &why);
	if (!file) return false;
	errno = 0;
	if (std::fwrite(text.data(), 1, text.size(), file->file()) != text.size() || !file->flush() || !file->leave()) {
		why = errno != 0 ? std::strerror(errno) : "is the disk full?";
		return false;
	}
	step.work = work;
	step.made.size = text.size();
	const Digest d = sha256(text.data(), text.size());
	step.made.sum = hex(d.data(), d.size());
	return true;
}

void ConvertFolder::remove_empty_folders(const std::string& rel) {
	std::error_code e;
	for (fs::path dir = fs::path(rel).parent_path(); !dir.empty(); dir = dir.parent_path())
		if (const fs::path full = fs::path(folder_) / dir; !fs::is_empty(full, e) || e || !fs::remove(full, e)) break;
}

std::vector<bool> ConvertFolder::take_away(const std::vector<std::string>& rels) {
	std::vector<bool> gone(rels.size(), false);
	std::vector<Move> moves;
	for (const std::string& rel : rels) {
		const auto made = record.find(rel);
		moves.push_back({rel, {}, {}, rel == kRecord ? record_sum_ : made != record.end() ? made->second.sum : std::string(), {}});
	}
	std::string why;
	if (moves.empty() || !stuck_.empty()) return gone;
	flush_folders();
	// (A disk that is full to the last byte takes no note either, and is what somebody makes room on.)
	const bool noted = begin(moves, why);
	for (size_t i = 0; i < moves.size(); ++i) {
		Move& m = moves[i];
		Answer a;
		// Without a note nobody would know what lies under the hidden name, were this broken off: only what is certain to go gets one.
		if (!noted && is_it(at(m.rel), m.was) != Is::It) continue;
		if (m.was.empty() || !to_aside(m, a)) {
			if (is_there(at(m.aside)) && !back(m.aside, m.rel, m.was)) unfinished_ = true;
			if (const auto made = record.find(m.rel); a.kind == Answer::Changed && made != record.end()) made->second.not_ours();
			continue;
		}
		if (is_there(at(m.aside)) && !remove_file(at(m.aside))) {
			if (!back(m.aside, m.rel, m.was)) unfinished_ = true;
			continue;
		}
		gone[i] = true;
		record.erase(m.rel);
		remove_empty_folders(m.rel);
	}
	if (noted && !unfinished_) note("done\n", false, why);
	return gone;
}

bool ConvertFolder::let_go(const std::string& work, const std::string& sum) { return !is_there(work) || ((sum.empty() || sum_of(work) == sum) && remove_file(work)); }

// --- A job's beginning and end --------------------------------------------------------------------

bool ConvertFolder::look(std::string& refused) {
	if (!read_record(refused)) return false;
	std::vector<Group> groups;
	std::vector<std::string> works;
	size_t good = 0;
	if (is_a_file(at(kNotes)) && read_notes(text_in(at(kNotes)), groups, works, good))
		for (const Group& g : groups)
			if (g.state == Group::Done) now_made(g.moves);
	return true;
}

bool ConvertFolder::open(std::string& refused) {
	bool busy = false;
	std::string why;
	lock_ = LockedFile::open(at(kNotes), busy, &why);
	if (!lock_) {
		refused = busy ? "another Arietta is writing files into this folder: nothing was made or removed" : "the folder cannot be written into (" + why + ")";
		return false;
	}
	std::string text;
	std::vector<char> piece(1 << 16);
	for (size_t n; (n = std::fread(piece.data(), 1, piece.size(), lock_->file())) > 0;) text.append(piece.data(), n);
	std::vector<Group> groups;
	std::vector<std::string> works;
	size_t good = 0;
	const bool nothing = says_nothing(text);
	bool ok = true;
	if (std::ferror(lock_->file()) || (!nothing && !read_notes(text, groups, works, good))) {
		refused = "the folder's notes of a job that was broken off (" + std::string(kNotes) + ") are not such as this Arietta can read: nothing was made or removed";
		ok = false;
	}
	if (!ok || !read_record(refused)) {
		if (nothing) lock_->remove();
		lock_.reset();
		return false;
	}
	noted_ = good;
	cut_to(lock_->file(), noted_);
	if (nothing) return true;

	for (const Group& g : groups) {
		if (g.state == Group::Undone) continue;
		const auto is_put = [](const Move& m) { return !m.work.empty(); };
		if (g.state == Group::Done || std::all_of(g.moves.begin(), g.moves.end(), [&](const Move& m) { return !is_put(m) || (stays_inside(folder_, m.rel) && sum_of(at(m.rel)) == m.made.sum); })) {
			now_made(g.moves);
			finish(g.moves);
			if (g.state == Group::Open) note("done\n", false, why);
			continue;
		}
		if (undo(g.moves, true)) {
			note("undone\n", false, why);
		} else {
			stuck_ = "a file that a job before moved out of the way could not be put back to its place in the folder";
		}
	}
	std::map<std::string, std::string> whole;      // by their hidden names: the sums of the new files that were ready
	for (const Group& g : groups)
		for (const Move& m : g.moves)
			if (!m.work.empty()) whole[m.work] = m.made.sum;
	for (const std::string& work : works) {
		// (One that was not ready is known by its name alone, which is one of chance and was written down before.)
		const std::string name = fs::path(work).filename().generic_string();
		if (inside_path(work) && name.starts_with(".arietta-") && name.find(".writing") != std::string::npos && stays_inside(folder_, work) && is_a_file(at(work))) let_go(at(work), whole[work]);
	}
	if (!stuck_.empty()) {
		refused = stuck_ + ": nothing was made or removed";
		lock_.reset();
		return false;
	}
	// (The record may have been read in the middle of its own change.)
	if (record_sum_.empty() && is_there(at(kRecord))) {
		const Record noted = std::move(record);
		if (!read_record(refused)) return lock_.reset(), false;
		for (const auto& [rel, made] : noted) record[rel] = made;
	}
	return true;
}

bool ConvertFolder::close(std::string& error) {
	// (What cannot be looked at now may be there.)
	for (auto it = record.begin(); it != record.end();) it = kind_of(at(it->first)) == fs::file_type::not_found ? record.erase(it) : std::next(it);
	std::string text = std::string(kRecordHead) + "\n", why;
	for (const auto& [rel, made] : record) text += lines_of(rel, made);
	bool ok = stuck_.empty();
	why = stuck_;
	if (ok && record.empty()) {
		ok = record_sum_.empty() || take_away({kRecord})[0];
		if (!ok) why = "it is not the one this job began with";
	} else if (ok && text != record_text_) {
		Step step;
		step.rel = kRecord;
		step.was = record_sum_;
		ok = write(text, step, why);
		if (ok) {
			const Answer a = put({step});
			ok = a.kind == Answer::Done;
			why = a.why;
			if (!ok) discard(step.work, step.made.sum);
		}
	}
	if (!ok) error = "the folder's record of what was made in it could not be written (" + why + "): it is when the folder is next written into";
	if (ok && !unfinished_) lock_->remove();
	lock_.reset();
	return ok;
}

}  // namespace arietta
