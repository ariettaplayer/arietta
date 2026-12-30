// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/whereabouts.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <thread>

#include "library/file_signature.h"

namespace arietta {

namespace {

using Same = Whereabouts::Same;
using Row = Whereabouts::Row;
using File = Whereabouts::File;
using Is = Row::Is;

constexpr size_t kMany = 100;          // of so many files with the same music (silence, a test tone) nobody asks which is which, but for what they say of it

std::string_view name_of(std::string_view path) { return path.substr(path.rfind('/') + 1); }        // (npos + 1: from the beginning)

std::string folder_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// How many of the last parts of their paths two files share, the file's name first.
int shared_end(const std::string& a, const std::string& b) {
	int parts = 0;
	for (size_t at = 1;; ++at) {
		const bool end_a = at > a.size(), end_b = at > b.size();
		if (end_a || end_b) return parts + ((end_a || a[a.size() - at] == '/') && (end_b || b[b.size() - at] == '/'));
		if (a[a.size() - at] != b[b.size() - at]) return parts;
		parts += a[a.size() - at] == '/';
	}
}

// A fingerprint that says whose and which album's song it is. ("Track 01" of a disc nobody named is on every such disc.)
bool says_enough(const std::string& print) {
	if (print.starts_with("mb:")) return true;
	size_t from = 2;
	for (int part = 0; part < (print.starts_with("t:") ? 3 : 2); ++part) {
		const size_t to = print.find('|', from);
		if (to == std::string::npos || to == from) return false;
		from = to + 1;
	}
	return true;
}

// By the tenth of a second; what is as long to the fiftieth is in the same or the next. (0: a file that does not say it. Less: not asked.)
int64_t tenths(double seconds) { return (int64_t)std::floor(seconds * 10); }
bool as_long(double a, double b) { return a >= 0 && b >= 0 && std::fabs(a - b) <= 0.02; }

double length_of(const FileRecord& record) { return Library::what_it_says(record).seconds; }

Same compared(const FileSignature& now, const std::string& was) {
	if (now.text.empty()) return Same::CannotSay;
	if (now.text == was) return now.strong ? Same::Yes : Same::Likely;
	return now.certain ? Same::No : Same::CannotSay;
}

bool opens(const std::string& path) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	const bool reads = std::fgetc(f) != EOF || !std::ferror(f);
	std::fclose(f);
	return reads;
}

}  // namespace

std::vector<Same> Whereabouts::same_music(const std::vector<const Row*>& rows, const std::string& full, int64_t size, std::string now) {
	std::vector<Same> out(rows.size(), Same::CannotSay);
	std::vector<int64_t> sizes;                    // the fourth kind holds its file's size: made as if the file were of each
	std::vector<size_t> of_fourth;
	std::map<int, FileSignature> older;
	for (size_t i = 0; i < rows.size(); ++i) {
		const std::string& was = rows[i]->signature;
		const int kind = signature_kind(was);
		if (was.empty()) continue;
		if (kind == kSignatureKind) {
			if (now.empty()) now = file_signature(full);
			if (now.empty()) return out;               // (it cannot be read)
			out[i] = now != was ? Same::No : strong_signature(was) ? Same::Yes : Same::Likely;
		} else if (kind == 4) {
			sizes.push_back(rows[i]->size);
			of_fourth.push_back(i);
		} else if (rows[i]->size == size) {
			const auto [at, first] = older.try_emplace(kind);
			if (first) at->second = sign_file(full, kind);
			out[i] = compared(at->second, was);
		}
	}
	if (!sizes.empty()) {
		const std::vector<FileSignature> as = sign_file_as(full, sizes);
		for (size_t i = 0; i < as.size(); ++i) out[of_fourth[i]] = compared(as[i], rows[of_fourth[i]]->signature);
	}
	return out;
}

bool in_parallel(size_t count, const std::function<void(size_t)>& each, const std::function<const std::string&(size_t)>& name, const std::function<bool()>& cancelled,
                 const std::function<void(const std::string&)>& looking_at) {
	if (count == 0) return true;
	std::atomic<size_t> next{0}, working{std::min<size_t>(4, count)};
	std::atomic<bool> stop{false};
	std::vector<std::thread> workers;
	for (size_t i = 0, threads = working; i < threads; ++i)
		workers.emplace_back([&] {
			for (size_t k; !stop && (k = next++) < count;) each(k);
			--working;
		});
	for (int waited = 0; working > 0; ++waited) {
		if (cancelled()) stop = true;
		if (const size_t at = std::min(next.load(), count)) looking_at(name(at - 1));
		std::this_thread::sleep_for(std::chrono::milliseconds(std::min(20, 1 + waited)));
	}
	for (std::thread& w : workers) w.join();
	return !stop;
}

// How unlikely it is that a file is this one of several with the same music: least of all where it says something else of it; then
// where the gone one had gone before the last scan already, or may only be away with its disk; then by how far apart the two lie.
int Whereabouts::far(const Row& row, const File& file) const {
	const bool said = !row.print.empty() && row.print == file.print;
	return (said ? 0 : 10000) + (row.was_missing ? 2000 : 0) + (!row.here && with.away(with.root_paths.at(row.root), folder_of(row.path)) ? 1000 : 0) + (row.root == file.root ? 0 : 500) -
	       std::min(shared_end(row.path, file.path), 499);
}

void Whereabouts::find(Row& row, File& file) {
	row.is = Is::Found;
	row.now = &file;
	file.holds = &row;
}

// The same music, known from some files and lying in some others: those that are nearest belong together. What is left over of
// what is known goes to one of those found, too: they were copies of one another.
void Whereabouts::pair_up(std::vector<Row*> these, const std::vector<File*>& those) {
	if (these.size() > 1) {
		// (Of two that are as near: the copy that came last, which the listener went on with, or the one they said something of.)
		std::map<const Row*, bool> said;
		for (const Row* r : these) said[r] = library_.said_something(r->id);
		std::stable_sort(these.begin(), these.end(), [&](const Row* a, const Row* b) { return came_later(*a, *b) || (!came_later(*b, *a) && said[a] > said[b]); });
	}
	struct Fit {
		int far;
		Row* row;
		File* file;
	};
	std::vector<Fit> fits;
	for (Row* r : these)
		for (File* f : those) fits.push_back({these.size() == 1 && those.size() == 1 ? 0 : far(*r, *f), r, f});
	std::stable_sort(fits.begin(), fits.end(), [](const Fit& a, const Fit& b) { return a.far < b.far; });
	for (const Fit& f : fits)
		if (f.row->is == Is::Sought && !f.file->holds) find(*f.row, *f.file);
	for (Row* r : these) {
		if (r->is != Is::Sought) continue;
		// (Not one that went long before to what goes on from there now, unless that can be a copy of it.)
		const auto twin = std::find_if(these.begin(), these.end(), [&](const Row* o) { return o->is == Is::Found && (o->was_missing == r->was_missing || came_later(*o, *r)); });
		if (twin != these.end()) r->twin = (*twin)->id;
	}
}

bool Whereabouts::by_bytes() {
	std::map<int64_t, std::set<int>> kinds;            // of signatures that the gone files of a size have
	for (const Row& r : rows)
		if (r.is == Is::Sought && !r.here && !r.signature.empty()) kinds[r.size].insert(signature_kind(r.signature));
	struct Made {
		File* file;
		int kind;
		FileSignature signature{};
	};
	std::vector<Made> made;
	if (!kinds.empty())
		for (File& f : files)
			if (const auto of = kinds.find(f.size); !f.row && of != kinds.end())
				for (const int kind : of->second) made.push_back({&f, kind});
	if (!in_parallel(made.size(), [&](size_t i) { made[i].signature = sign_file(made[i].file->full, made[i].kind); }, [&](size_t i) -> const std::string& { return made[i].file->full; }, with.cancelled, with.looking_at)) return false;

	std::unordered_map<std::string_view, std::vector<Row*>> gone_with;
	std::unordered_map<std::string_view, std::vector<File*>> come_with;
	std::unordered_map<const File*, std::vector<std::string_view>> has;
	for (Row& r : rows)
		if (r.is == Is::Sought && !r.here && !r.signature.empty()) gone_with[r.signature].push_back(&r);
	for (const Made& m : made)
		if (m.signature.strong && gone_with.count(m.signature.text)) {
			come_with[m.signature.text].push_back(m.file);
			has[m.file].push_back(m.signature.text);
		}
	for (File& first : files) {
		const auto its = has.find(&first);
		if (its == has.end() || first.holds) continue;
		if (with.cancelled()) return false;
		std::vector<Row*> these;
		std::vector<File*> those;
		bool many = false;
		for (const std::string_view signature : its->second) {
			const std::vector<Row*>& r = gone_with.at(signature);
			const std::vector<File*>& f = come_with.at(signature);
			many = many || r.size() > kMany || f.size() > kMany;
			if (many) break;
			for (Row* one : r)
				if (one->is == Is::Sought) these.push_back(one);
			for (File* one : f)
				if (!one->holds && std::find(those.begin(), those.end(), one) == those.end()) those.push_back(one);
		}
		// (One of which two came is neither; and the same sound on an album and on a collection, say, tells once it is read which is which.)
		if (many || these.empty() || (these.size() == 1 && those.size() > 1)) continue;
		if (std::any_of(these.begin(), these.end(), [&](const Row* r) { return r->print != these[0]->print; })) continue;
		pair_up(these, those);
	}
	return true;
}

void Whereabouts::begin_reading() {
	const bool older = library_.has_older_signatures();
	for (Row& r : rows) {
		if (r.is != Is::Sought) continue;
		if (!r.print.empty()) prints_.insert(r.print);
		if (signature_kind(r.signature) == kSignatureKind && !r.signature.empty()) {
			signatures_.insert(r.signature);
			// (Its music may lie in a file that is signed as an older kind does.)
			if (older) r.seconds = library_.what_it_said(r.id).seconds;
			continue;
		}
		sizes_.insert(r.size);
		// (One of the fourth kind is of the file's size too: with tags of another length its music is as long as it was.)
		if (signature_kind(r.signature) == 4 && r.size >= kSignedWhole) r.seconds = library_.what_it_said(r.id).seconds;
		if (r.seconds >= 0) lengths_.insert(tenths(r.seconds));
	}
}

// Whether a file holds what is known of it, whatever was written into it since.
bool Whereabouts::sure_of(const Row& row, const File& file) const {
	const bool its_own = row.here == &file;
	if (its_own && !row.unread && !file.doubtful && row.size == file.size && row.mtime == file.mtime) return true;
	const Same same = same_music({&row}, file.full, file.size, file.record.signature)[0];
	return same == Same::Yes || (same == Same::Likely && its_own);
}

bool Whereabouts::read(File& file, FileRecord&& record) {
	file.record = std::move(record);
	file.print = Library::fingerprint(file.record);
	const bool readable = file.record.problem.empty();
	Row* const row = file.holds ? file.holds : file.row;
	if (row && row->is != Is::Left && (readable ? sure_of(*row, file) : file.holds != nullptr)) {
		file.holds = row;
		row->is = row->here == &file ? Is::Here : Is::Found;
		row->now = &file;
		return true;
	}
	if (file.holds) {                                  // (written to since a moment ago)
		file.holds->is = Is::Sought;
		file.holds->now = nullptr;
		file.holds = nullptr;
	}
	const auto may_be_known = [&] {
		if (signatures_.count(file.record.signature) || sizes_.count(file.size) || prints_.count(file.print)) return true;
		if (lengths_.empty()) return false;
		const int64_t at = tenths(length_of(file.record));
		return lengths_.count(at - 1) || lengths_.count(at) || lengths_.count(at + 1);
	};
	if (!file.row && (!readable || !may_be_known())) return true;
	kept_.push_back(&file);
	return false;
}

bool Whereabouts::decide() {
	for (Row& r : rows)
		if (r.is == Is::Sought && r.here && !r.here->answered) r.is = Is::Left;
	if (!by_music()) return false;
	by_little();
	if (!known_elsewhere() || !in_copies()) return false;
	by_words();
	at_their_places();
	if (!in_copies_by_words()) return false;
	for (Row& r : rows)
		if (r.is == Is::Sought) r.is = r.spoilt ? Is::Left : Is::Gone;
	return true;
}

// 1. The same music.
bool Whereabouts::by_music() {
	struct Music {
		std::vector<Row*> known;
		std::vector<File*> lies_in;
	};
	std::map<std::string, Music> all;                  // by the signature of today's kind
	std::vector<File*> to_compare;
	for (File* f : kept_)
		if (open(*f) && strong_signature(f->record.signature)) {
			all[f->record.signature].lies_in.push_back(f);
			to_compare.push_back(f);
		}
	std::unordered_multimap<int64_t, Row*> of_size, of_length;      // those with an older kind's
	for (Row& r : rows) {
		if (r.is != Is::Sought || r.signature.empty()) continue;
		if (signature_kind(r.signature) == kSignatureKind) {
			if (const auto at = all.find(r.signature); at != all.end()) at->second.known.push_back(&r);
			continue;
		}
		of_size.emplace(r.size, &r);
		if (r.seconds >= 0) of_length.emplace(tenths(r.seconds), &r);
	}
	if (!of_size.empty()) {
		std::vector<std::vector<Row*>> holds(to_compare.size());
		const auto compare = [&](size_t i) {
			const File& f = *to_compare[i];
			std::vector<Row*> could;
			for (auto [at, end] = of_size.equal_range(f.size); at != end; ++at) could.push_back(at->second);
			if (const double seconds = length_of(f.record); !of_length.empty() && f.size >= kSignedWhole)
				for (int64_t near = tenths(seconds) - 1; near <= tenths(seconds) + 1; ++near)
					for (auto [at, end] = of_length.equal_range(near); at != end; ++at)
						if (at->second->size != f.size && as_long(at->second->seconds, seconds)) could.push_back(at->second);
			if (could.empty()) return;
			const std::vector<Same> same = same_music({could.begin(), could.end()}, f.full, f.size, f.record.signature);
			for (size_t k = 0; k < could.size(); ++k)
				if (same[k] == Same::Yes) holds[i].push_back(could[k]);
		};
		if (!in_parallel(to_compare.size(), compare, [&](size_t i) -> const std::string& { return to_compare[i]->full; }, with.cancelled, with.looking_at)) return false;
		std::unordered_set<const Row*> seen;
		for (size_t i = 0; i < holds.size(); ++i)
			for (Row* r : holds[i])
				if (seen.insert(r).second) all[to_compare[i]->record.signature].known.push_back(r);
	}
	for (auto& [signature, m] : all) {
		if (m.known.empty()) continue;
		if (with.cancelled()) return false;
		const bool many = m.known.size() > kMany || m.lies_in.size() > kMany;
		if (!many && m.lies_in.size() <= m.known.size()) {
			pair_up(m.known, m.lies_in);
		} else {
			// More files than there were: only one that alone says the same as before.
			std::map<std::string, std::pair<std::vector<Row*>, std::vector<File*>>> saying;
			for (Row* r : m.known) saying[r->print].first.push_back(r);
			for (File* f : m.lies_in) saying[f->print].second.push_back(f);
			for (auto& [print, s] : saying)
				if (!print.empty() && s.second.size() == 1 && !s.first.empty() && (!many || s.first.size() == 1)) pair_up(std::move(s.first), std::move(s.second));
		}
		bool left = false;
		for (File* f : m.lies_in)
			if (!f->holds) f->known_music = left = true;
		for (Row* r : m.known) {
			r->either = left && r->is == Is::Sought;
			r->elsewhere = r->is == Is::Sought && std::any_of(m.lies_in.begin(), m.lies_in.end(), [](const File* f) { return f->holds != nullptr; });
		}
	}
	return true;
}

// What was moved as it is and whose signature says little (silence, a kind of file whose music is not found, one of a kind that looked at
// a passage or two), or that was read before there were signatures: its size and time, and what it says of its music or, where that
// is nothing, its name. One on either side.
void Whereabouts::by_little() {
	std::map<std::pair<int64_t, int64_t>, std::vector<Row*>> of_stat;
	for (Row& r : rows)
		if (r.is == Is::Sought && !r.either && !strong_signature(r.signature)) of_stat[{r.size, r.mtime}].push_back(&r);
	if (of_stat.empty()) return;
	std::map<Row*, std::vector<File*>> could;
	std::map<File*, int> asked;
	const auto taken = [](const Row* r) { return r && r->is == Is::Found; };
	for (File* f : kept_) {
		const auto same = of_stat.find({f->size, f->mtime});
		if (!open(*f) || same == of_stat.end()) continue;
		for (Row* r : same->second) {
			if (r->here == f || r->print != f->print) continue;
			// (Or both changed places: what is known to be another's lies where it lay, and its own went from where this is.)
			const bool named = !r->print.empty() || name_of(r->path) == name_of(f->path) || (r->here && r->here->holds && taken(f->row)) ||
			                   (r->signature.empty() && r->root == f->root && folder_of(r->path) == folder_of(f->path));
			if (!named || (!r->signature.empty() && same_music({r}, f->full, f->size, f->record.signature)[0] < Same::Likely)) continue;
			could[r].push_back(f);
			++asked[f];
		}
	}
	for (const auto& [r, those] : could)
		if (those.size() == 1 && asked[those[0]] == 1) find(*r, *those[0]);
}

// Of what still lies, or may lie, at its own path: whether its music is known to be elsewhere, or what is there to be
// something else that is known. Then what lies there is a new file, and not a better one of the same song; but for one that says the
// same of its music.
bool Whereabouts::known_elsewhere() {
	look_around();
	Asked asked;
	std::vector<Row*> at_place;
	for (Row& r : rows) {
		if (r.is != Is::Sought || !r.here) continue;
		File& f = *r.here;
		if (f.holds) {
			r.is = Is::Gone;
			continue;
		}
		if (!r.print.empty() && r.print == f.print) continue;
		if (f.known_music || r.either || r.elsewhere) {
			r.is = Is::Gone;
			continue;
		}
		at_place.push_back(&r);
		for (There* t : hints(r, true)) asked[t].push_back(&r);
	}
	std::map<std::pair<const Row*, const There*>, Same> same;
	if (!look_at(asked, same)) return false;
	for (const auto& [pair, is] : same)
		if (is == Same::Yes) const_cast<Row*>(pair.first)->is = Is::Gone;
	// (It may be in one that cannot be opened just now.)
	for (Row* r : at_place)
		if (r->unsure) r->is = Is::Gone;
	// And the other way round. (That it is the music a file was known to hold is enough, whatever that one holds now.)
	std::vector<std::pair<Row*, std::vector<Row>>> others;
	for (Row* r : at_place) {
		const File& f = *r->here;
		if (r->is != Is::Sought || !open(f) || !strong_signature(f.record.signature)) continue;
		if (of_bytes_.count(f.record.signature)) {
			r->is = Is::Gone;
			continue;
		}
		std::vector<Row> older;
		const auto add = [&](const There& t) {
			if (t.is.unread || t.is.signature.empty() || signature_kind(t.is.signature) == kSignatureKind) return;
			older.emplace_back();
			older.back().size = t.is.size;
			older.back().signature = t.is.signature;
		};
		for (auto [at, end] = of_size_.equal_range(f.size); at != end; ++at) add(*at->second);
		if (const double seconds = length_of(f.record); f.size >= kSignedWhole)
			for (int64_t near = tenths(seconds) - 1; near <= tenths(seconds) + 1; ++near)
				for (auto [at, end] = of_length_.equal_range(near); at != end; ++at)
					if (at->second->is.size != f.size && at->second->is.size >= kSignedWhole && as_long(at->second->seconds, seconds)) add(*at->second);
		if (!older.empty()) others.emplace_back(r, std::move(older));
	}
	std::vector<char> known(others.size());
	const auto compare = [&](size_t i) {
		std::vector<const Row*> these;
		for (const Row& r : others[i].second) these.push_back(&r);
		const File& f = *others[i].first->here;
		const std::vector<Same> is = same_music(these, f.full, f.size, f.record.signature);
		known[i] = std::find(is.begin(), is.end(), Same::Yes) != is.end();
	};
	if (!in_parallel(others.size(), compare, [&](size_t i) -> const std::string& { return others[i].first->here->full; }, with.cancelled, with.looking_at)) return false;
	for (size_t i = 0; i < others.size(); ++i)
		if (known[i]) others[i].first->is = Is::Gone;
	return true;
}

// What the library knows of the files this scan has not decided on, as far as it may matter.
void Whereabouts::look_around() {
	std::unordered_set<int64_t> own, shut, sizes;
	std::unordered_set<std::string> prints, signatures;
	std::unordered_map<int64_t, const File*> read_now;
	const std::unordered_set<const File*> kept(kept_.begin(), kept_.end());
	bool lengths = false, any = false;
	for (const Row& r : rows) {
		if ((r.is == Is::Here || r.is == Is::Found) && !kept.count(r.now)) {
			if (r.now && !r.now->record.signature.empty()) read_now.emplace(r.id, r.now);
			continue;
		}
		if (r.is == Is::Left) {
			// (Out of reach just now: what it held may be there still.)
			if (!r.unread) shut.insert(r.id);
			continue;
		}
		own.insert(r.id);
		if (r.is != Is::Sought && r.is != Is::Gone) continue;
		any = true;
		sizes.insert(r.size);
		if (!r.signature.empty()) signatures.insert(r.signature);
		if (says_enough(r.print)) prints.insert(r.print);
		lengths = lengths || (r.seconds >= 0 && (!r.was_missing || !with.came_now.empty() || !with.roots_partly.empty()));
		if (r.is == Is::Sought && r.here && open(*r.here)) {
			sizes.insert(r.here->size);
			signatures.insert(r.here->record.signature);
			lengths = lengths || (strong_signature(r.here->record.signature) && r.here->size >= kSignedWhole && r.print != r.here->print);
		}
	}
	if (!any) return;
	if (lengths) sizes.clear(), prints.clear(), signatures.clear();        // (all of them)
	std::unordered_map<int64_t, double> seconds;
	if (lengths) seconds = library_.lengths_of_files();
	for (Library::FileThere& t : library_.files_like(sizes, prints, signatures)) {
		if (own.count(t.id)) continue;
		There& there = there_.emplace_back();
		const std::string& root = with.root_paths.at(t.root);
		there.full = (root == "/" ? std::string() : root) + "/" + t.inside;
		if (const auto at = read_now.find(t.id); at != read_now.end()) there.now = at->second->record.signature;
		there.is = std::move(t);
		of_size_.emplace(there.is.size, &there);
		if (const auto at = seconds.find(there.is.id); at != seconds.end()) {
			there.seconds = at->second;
			of_length_.emplace(tenths(at->second), &there);
		}
		if (shut.count(there.is.id)) there.is.unread = false;
		if (there.is.unread) continue;
		if (!there.is.signature.empty()) of_bytes_[there.is.signature].push_back(&there);
		if (!there.is.fingerprint.empty()) of_print_[there.is.fingerprint].push_back(&there);
	}
}

// Whether a file can be a copy of a gone one: it came by a later scan, or is there again since a moment ago.
bool Whereabouts::later(const There& t, const Row& row) const { return with.came_now.count(t.is.id) || came_later(t.is, row); }

// Files of the library that may hold what is looked for: with the same signature; else (or `all`: as well), where theirs is of another kind and
// cannot be compared as it is, those of its size, or whose music is as long.
std::vector<Whereabouts::There*> Whereabouts::hints(const Row& row, bool all) const {
	std::vector<There*> out;
	if (row.signature.empty()) return out;
	if (const auto at = of_bytes_.find(row.signature); at != of_bytes_.end()) out = at->second;
	if (!all && !out.empty()) return out;
	const int kind = signature_kind(row.signature);
	const auto add = [&](There* t) {
		// (Two of the fourth kind that are of files of other sizes say nothing of one another.)
		if (!t->is.unread && !t->is.signature.empty() && signature_kind(t->is.signature) == kind && !(kind == 4 && t->is.size != row.size)) return;
		// (Both were there at the last scan already, which looked at them: nobody opens a file at every scan for what can never be joined.)
		if (!all && row.was_missing && t->now.empty() && !with.came_now.count(t->is.id) && !with.roots_partly.count(t->is.root)) return;
		out.push_back(t);
	};
	for (auto [at, end] = of_size_.equal_range(row.size); at != end; ++at) add(at->second);
	if (row.seconds >= 0)
		for (int64_t near = tenths(row.seconds) - 1; near <= tenths(row.seconds) + 1; ++near)
			for (auto [at, end] = of_length_.equal_range(near); at != end; ++at)
				if (at->second->is.size != row.size && as_long(at->second->seconds, row.seconds)) add(at->second);
	return out;
}

bool Whereabouts::look_at(const Asked& asked, std::map<std::pair<const Row*, const There*>, Same>& out) {
	std::vector<const Asked::value_type*> all;
	for (const auto& one : asked) all.push_back(&one);
	std::vector<std::vector<Same>> same(all.size());
	const auto compare = [&](size_t i) {
		const auto& [t, these] = *all[i];
		if (t->made.empty()) t->made = t->now;
		if (t->made.empty() && std::any_of(these.begin(), these.end(), [](const Row* r) { return signature_kind(r->signature) == kSignatureKind; })) t->made = file_signature(t->full);
		same[i] = same_music({these.begin(), these.end()}, t->full, t->is.size, t->made);
	};
	if (!in_parallel(all.size(), compare, [&](size_t i) -> const std::string& { return all[i]->first->full; }, with.cancelled, with.looking_at)) return false;
	for (size_t i = 0; i < all.size(); ++i) {
		const auto& [t, these] = *all[i];
		for (size_t k = 0; k < these.size(); ++k) {
			out[{these[k], t}] = same[i][k];
			if (same[i][k] >= Same::Likely) continue;
			if (same[i][k] == Same::CannotSay && !opens(t->full)) these[k]->unsure = true;
			else if (t->now.empty() && t->is.signature == these[k]->signature) stale.push_back(t->is.id);
		}
	}
	return true;
}

void Whereabouts::copied(Row& row, There& t) {
	row.is = Is::Copied;
	row.into = t.is.id;
	// (The same recording as part of another album, say. One that kept its name or time, or says the same of its music, was copied.)
	if (row.print == t.is.fingerprint || row.mtime == t.is.mtime || name_of(row.path) == t.is.name) return;
	const std::string was = library_.what_it_said(row.id).album, is = library_.what_it_said(t.is.id).album;
	row.other_album = !was.empty() && !is.empty() && was != is;
}

// A move to another disk is a copy and then a delete, and a scan in between (the watch asks for one) took the copy in as a
// file of its own. So what is gone is looked for among the files that came by a later scan as well. Only where nothing
// else could be it: of two copies that stay neither is the one that went. Not while it may be away with its disk: it is kept then, and itself when
// it is back. Several gone files can have been copied into one.
bool Whereabouts::in_copies() {
	const auto same_print = [](const Row& r, const There* t) { return !r.print.empty() && r.print == t->is.fingerprint; };
	const auto same_time = [](const Row& r, const There* t) { return r.mtime == t->is.mtime; };
	const auto same_name = [](const Row& r, const There* t) { return name_of(r.path) == t->is.name; };
	// Of several with the same bytes the likelier: tracks of one album can sound the same and be called differently.
	const auto narrow = [&](const Row& r, std::vector<There*>& these) {
		const auto keep = [&](const auto& which) {
			if (std::any_of(these.begin(), these.end(), which)) std::erase_if(these, [&](const There* t) { return !which(t); });
		};
		keep([&](const There* t) { return same_print(r, t) || same_time(r, t) || same_name(r, t); });
		keep([&](const There* t) { return same_print(r, t); });
	};
	Asked asked;
	std::vector<std::pair<Row*, std::vector<There*>>> looked_for;
	for (Row& r : rows) {
		if (!gone(r) || r.either || with.away(with.root_paths.at(r.root), folder_of(r.path))) continue;
		if (r.twin != 0) {
			if (library_.said_otherwise(r.id, r.twin)) continue;
			r.is = Is::Copied;
			r.into = r.twin;
			continue;
		}
		if (r.signature.empty()) {
			// Read before there were signatures: its size, time and name, where neither says anything of its music.
			std::vector<There*> these;
			for (auto [at, end] = of_size_.equal_range(r.size); at != end; ++at)
				if (There* t = at->second; !t->is.unread && r.print.empty() && t->is.fingerprint.empty() && same_time(r, t) && same_name(r, t) && later(*t, r)) these.push_back(t);
			if (these.size() == 1 && !library_.said_otherwise(r.id, these[0]->is.id)) copied(r, *these[0]);
			continue;
		}
		std::vector<There*> these = hints(r);
		const bool as_known = !these.empty() && !these[0]->is.unread && these[0]->is.signature == r.signature;
		std::erase_if(these, [&](const There* t) { return !later(*t, r); });
		if (as_known) {
			if (these.size() > kMany) std::erase_if(these, [&](const There* t) { return !same_print(r, t); });
			else narrow(r, these);
			r.either = these.size() > 1;
			if (r.either) continue;
		}
		std::erase_if(these, [&](const There* t) { return library_.said_otherwise(r.id, t->is.id); });
		// (Silence: what it says of its music, or its time and name, as well.)
		if (signature_kind(r.signature) == kSignatureKind && !strong_signature(r.signature))
			std::erase_if(these, [&](const There* t) { return !same_print(r, t) && !(r.print.empty() && t->is.fingerprint.empty() && same_time(r, t) && same_name(r, t)); });
		if (these.empty()) continue;
		for (There* t : these) asked[t].push_back(&r);
		looked_for.emplace_back(&r, std::move(these));
	}
	std::map<std::pair<const Row*, const There*>, Same> same;
	if (!look_at(asked, same)) return false;
	for (auto& [r, these] : looked_for) {
		std::erase_if(these, [&](const There* t) {
			const Same is = same.at({r, t});
			return is != Same::Yes && !(is == Same::Likely && (same_print(*r, t) || (r->print.empty() && t->is.fingerprint.empty() && same_time(*r, t) && same_name(*r, t))));
		});
		narrow(*r, these);
		r->either = these.size() > 1;
		if (these.size() == 1) copied(*r, *these[0]);
	}
	return true;
}

// 2. What a file says of its music, where that is said of one alone.
void Whereabouts::by_words() {
	std::map<std::string, std::pair<std::vector<Row*>, std::vector<File*>>> saying;
	for (Row& r : rows)
		if (!r.either && says_enough(r.print) && (gone(r) || (r.is == Is::Sought && r.print != r.here->print))) saying[r.print].first.push_back(&r);
	if (saying.empty()) return;
	for (File* f : kept_)
		if (open(*f) && !(f->row && f->row->is == Is::Sought && f->row->print == f->print))
			if (const auto at = saying.find(f->print); at != saying.end()) at->second.second.push_back(f);
	for (auto& [print, s] : saying) {
		auto& [these, those] = s;
		if (those.size() != 1) continue;
		if (std::any_of(these.begin(), these.end(), [](const Row* r) { return !r->was_missing; })) std::erase_if(these, [](const Row* r) { return r->was_missing; });
		if (these.size() > 1 && std::any_of(these.begin(), these.end(), [&](const Row* r) { return r->signature != these[0]->signature || r->signature.empty(); })) continue;
		std::vector<Row*> displaced;                   // (as all that are sought: found, or displaced again)
		for (Row* r : these)
			if (r->is == Is::Gone) displaced.push_back(r), r->is = Is::Sought;
		pair_up(these, those);
		for (Row* r : displaced)
			if (r->is == Is::Sought) r->is = Is::Gone;
		File& f = *those[0];
		if (f.row && f.row != f.holds && f.row->is == Is::Sought) f.row->is = Is::Gone;
		for (Row* r : these)
			if (r->twin != 0 && gone(*r) && !library_.said_otherwise(r->id, r->twin)) r->is = Is::Copied, r->into = r->twin;
	}
}

// 3. What lies at its own path, and is not known to be anything else.
void Whereabouts::at_their_places() {
	for (Row& r : rows) {
		if (r.is != Is::Sought || !r.here) continue;
		File& f = *r.here;
		if (f.holds) {
			r.is = Is::Gone;
			continue;
		}
		if (f.record.problem.empty()) {
			const Library::FileSaid was = library_.what_it_said(r.id), is = Library::what_it_says(f.record);
			const bool said = !r.print.empty() && r.print == f.print;
			if (!said && was.another_song(is)) {
				r.is = Is::Gone;
				continue;
			}
			// What was gone already, or may lie where nobody can look just now, goes on only with what says that it is the same song.
			const bool named = !was.title.empty() && !is.title.empty() && !was.called_otherwise(is);
			if (!said && !named && ((r.was_missing && (!was.as_long(is) || was.called_otherwise(is))) || with.unseen || with.shut_sizes.count(r.size))) {
				r.is = Is::Gone;
				continue;
			}
			// (As long to the fiftieth of a second, and called the same: written to, where nobody can say more. What was put right for
			// another recording is not written into this one, Library::typed_for_another.)
			r.another = !(same_music({&r}, f.full, f.size, f.record.signature)[0] == Same::CannotSay && named && was.as_long(is));
		}
		r.is = Is::Here;
		r.now = &f;
		f.holds = &r;
	}
}

// And a copy that a tagger or an encoder has written to since it was made: by what it says of its music, the only file that says it, or the
// only one of its name.
bool Whereabouts::in_copies_by_words() {
	std::vector<std::pair<Row*, There*>> could;
	for (Row& r : rows) {
		if (!gone(r) || r.either || !says_enough(r.print) || with.away(with.root_paths.at(r.root), folder_of(r.path))) continue;
		const auto at = of_print_.find(r.print);
		if (at == of_print_.end()) continue;
		std::vector<There*> these = at->second;
		std::erase_if(these, [&](const There* t) { return !later(*t, r); });
		if (these.size() > 1) std::erase_if(these, [&](const There* t) { return t->is.name != name_of(r.path); });
		if (these.size() == 1 && !library_.said_otherwise(r.id, these[0]->is.id)) could.emplace_back(&r, these[0]);
	}
	// What the library knows such a file to say is true while its music is the one it was read with.
	std::vector<Row> as_known(could.size());
	std::vector<Same> same(could.size(), Same::Yes);
	for (size_t i = 0; i < could.size(); ++i) {
		as_known[i].size = could[i].second->is.size;
		as_known[i].signature = could[i].second->is.signature;
	}
	const auto compare = [&](size_t i) {
		if (could[i].second->now.empty()) same[i] = same_music({&as_known[i]}, could[i].second->full, as_known[i].size)[0];
	};
	if (!in_parallel(could.size(), compare, [&](size_t i) -> const std::string& { return could[i].second->full; }, with.cancelled, with.looking_at)) return false;
	for (size_t i = 0; i < could.size(); ++i) {
		if (same[i] >= Same::Likely) copied(*could[i].first, *could[i].second);
		else if (!opens(could[i].second->full)) could[i].first->unsure = true;
		else stale.push_back(could[i].second->is.id);      // (or read before there were signatures: with one, the next scan can tell)
	}
	return true;
}

}  // namespace arietta
