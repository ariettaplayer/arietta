// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/names_job.h"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <system_error>

#include "engine/file_swap.h"
#include "engine/numbers.h"
#include "library/file_signature.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/scanner.h"
#include "library/tag_writer.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

std::vector<NameChange> changes_of(const Library::NamesWork& work) {
	std::vector<NameChange> changes;
	for (const auto& [field, value] : work.names) changes.push_back({field, value});
	return changes;
}

std::vector<Library::NamesWork> work_of(Library& library, Written what, int64_t album, int64_t track) {
	if (what == Written::Ratings) return library.ratings_work(album, track);
	if (what == Written::Loudness) return library.loudness_tags_work(album, track);
	return library.names_work(album, track);
}

// What the library keeps as the time of a file: its own, and what the cue sheets beside it make of it (scanner.h).
class Times {
public:
	// Nothing where nobody can say.
	std::optional<int64_t> of(const std::string& file) {
		std::error_code ec;
		const fs::path path(file);
		const auto time = (int64_t)fs::last_write_time(path, ec).time_since_epoch().count();
		if (ec) return {};
		const auto [at, unknown] = sheets_.try_emplace(path.parent_path().generic_string());
		if (unknown) at->second = sheets_in(at->first);
		if (!at->second) return {};
		return (int64_t)((uint64_t)time + *at->second);
	}

private:
	std::map<std::string, std::optional<uint64_t>> sheets_;       // by folder: read once for all of a job's files in it
};

// Whether the file holds the recording that was read at the last scan. Its tags may be others (another program's,
// Arietta's own of a moment ago); what is another recording under the name must not get this one's names. Where
// the signature cannot tell two recordings apart (silence, a kind of file whose music is not found), or there is
// none, the file must be as it was altogether; time -1: put right or written by an Arietta before 1.0.0, which did not keep its time.
bool still_the_one(const Library::NamesWork& work, Times& times) {
	std::error_code ec;
	const auto size = (int64_t)fs::file_size(fs::path(work.path), ec);
	if (ec) return false;
	const auto untouched = [&] { return size == work.size && (work.mtime == -1 || times.of(work.path) == work.mtime); };
	if (work.signature.empty()) return untouched();
	const FileSignature now = sign_file(work.path, signature_kind(work.signature));
	return now.text == work.signature && (now.strong || untouched());
}
constexpr const char* kAnother = "it is not the file that was read at the last scan any more: scan again first";

}  // namespace

NamesResult names_plan(Library& library, int64_t album, int64_t track, Written what, const std::function<bool()>& cancelled) {
	NamesResult plan;
	Times times;
	for (const Library::NamesWork& work : work_of(library, what, album, track)) {
		if (cancelled && cancelled()) {
			plan.cancelled = true;
			break;
		}
		if (work.why_not.empty() && !work.left.empty()) {
			plan.kept.emplace_back(work.path, work.left);
			if (work.names.empty()) continue;
		}
		std::string why = work.why_not;
		if (why.empty() && !takes_names(work.path, &why)) {
			// `why` says it.
		} else if (why.empty()) {
			const std::vector<std::string> missing = names_missing(work.path, changes_of(work), &why);
			if (why.empty() && !still_the_one(work, times)) why = kAnother;
			if (why.empty()) {
				if (missing.empty()) ++plan.already;
				else ++plan.written;
				continue;
			}
		}
		plan.kept.emplace_back(work.path, why);
	}
	return plan;
}

NamesResult write_library_names(Library& library, int64_t album, int64_t track, const NamesOptions& options) {
	NamesResult result;
	Times times;
	const std::vector<Library::NamesWork> all = work_of(library, options.what, album, track);
	std::vector<const Library::NamesWork*> todo;
	for (const Library::NamesWork& work : all) {
		if (!work.why_not.empty()) result.kept.emplace_back(work.path, work.why_not);
		else if (!work.names.empty()) todo.push_back(&work);
		if (work.why_not.empty() && !work.left.empty()) result.kept.emplace_back(work.path, work.left);
	}
	NamesProgress progress;
	progress.files = todo.size();
	const auto report = [&] {
		if (options.progress) options.progress(progress);
	};
	report();
	if (todo.empty()) return result;

	// A file's copy is ready (or is not): the one step that changes the file, and the library's own part.
	const auto finish = [&](size_t at, NamesWrite&& prepared) {
		const Library::NamesWork& work = *todo[at];
		std::string why = prepared.problem;
		// The answer must be about the file that was asked about (a helper is not taken at its word).
		if (prepared.ok && !prepared.same) {
			std::error_code ec;
			const fs::path real = fs::canonical(fs::path(work.path), ec);
			if (ec || real.generic_string() != prepared.file) {
				give_up(prepared);
				prepared.ok = false;
				why = "the answer was about another file";
			}
		}
		// Neither the one that is there now nor the one that was looked at may be another recording.
		if (FileMark now; prepared.ok && (!still_the_one(work, times) || !mark_of(prepared.file, now) || !(now == prepared.seen))) {
			give_up(prepared);
			prepared.ok = false;
			why = kAnother;
		}
		const bool done = prepared.ok && put_in_place(prepared, &why);
		if (done) {
			// The file says it itself now: the library need not say it over the file any more.
			Library::Together change(library);
			for (const int64_t id : work.tracks)
				for (const auto& [field, value] : work.names) {
					// (What the file says now, which may be a star above the half asked for: noted as anything
					// else, the next reading would take the file's for a new rating by another program.)
					if (options.what == Written::Ratings) library.file_says_rating(id, prepared.rating >= 0 ? prepared.rating : std::atoi(value.c_str()));
					else if (options.what == Written::Loudness) library.file_says_loudness(id, field, parse_number(value));
					else library.file_says_name(id, field, value);
				}
			if (!prepared.same) {
				std::error_code ec;
				const auto size = (int64_t)fs::file_size(fs::path(work.path), ec);
				if (!ec) library.file_written(work.file, size, times.of(work.path).value_or(-1), file_signature(work.path));
			}
			change.done();
			if (prepared.same) ++result.already;
			else ++result.written;
		} else {
			result.kept.emplace_back(work.path, why.empty() ? "it could not be written" : why);
		}
		++progress.done;
		progress.current = work.path;
		report();
	};

	ProbePool::Options pool_options;
	pool_options.helper = options.helper;
	pool_options.workers = options.workers > 0 ? options.workers : 2;
	pool_options.seconds_per_file = 600;
	// The copies beside the files: also beside the one a link leads to, which is what is written.
	std::vector<std::string> files;
	for (const auto* t : todo) {
		const std::filesystem::path path(t->path);
		pool_options.write_in.push_back(path.parent_path().generic_string());
		std::error_code ec;
		const std::filesystem::path real = std::filesystem::canonical(path, ec);
		files.push_back((ec ? path : real).generic_string());
		if (!ec && real.parent_path() != path.parent_path()) pool_options.write_in.push_back(real.parent_path().generic_string());
	}
	clear_left_copies(files);
	ProbePool pool(pool_options);
	result.isolated = pool.isolated();
	const auto here = [&](size_t at) { finish(at, prepare_names(todo[at]->path, changes_of(*todo[at]), options.cancelled)); };
	if (!result.isolated) {
		for (size_t at = 0; at < todo.size(); ++at) {
			if (options.cancelled && options.cancelled()) {
				result.cancelled = true;
				break;
			}
			here(at);
		}
		return result;
	}

	std::vector<std::string> questions, copies;
	std::vector<double> limits;
	for (const Library::NamesWork* work : todo) {
		std::error_code ec;
		const fs::path real = fs::canonical(fs::path(work->path), ec);
		copies.push_back(ec ? std::string() : working_copy_name(real.generic_string()));
		questions.push_back(names_question(work->path, changes_of(*work), copies.back()));
		// A copy is written and two files are decoded: time by the file's length, with a slow disk in mind.
		const auto size = fs::file_size(work->path, ec);
		limits.push_back(options.seconds_per_file > 0 ? options.seconds_per_file : 180.0 + (ec ? 0.0 : (double)size / (1 << 20)));
	}
	std::vector<bool> answered(todo.size(), false);
	// Whatever a helper that did not come to its end left beside the file.
	const auto remove_leftover = [&](size_t at) {
		std::error_code ec;
		if (!copies[at].empty()) fs::remove(copies[at], ec);
	};
	const bool all_asked = pool.ask_all(
		questions,
		[&](size_t at, std::string&& answer, const std::string& problem) {
			answered[at] = true;
			NamesWrite prepared;
			if (problem == kNoReader) {
				here(at);
				return;
			}
			if (!problem.empty() || !unpack(answer, prepared)) {
				// The helper died, hung or answered nonsense: nothing has changed but for the copy it may have left.
				remove_leftover(at);
				prepared = NamesWrite{};
				prepared.problem = "the work on it broke off, and the file is as it was (" + (problem.empty() ? std::string("no answer that makes sense") : problem) + ")";
			}
			finish(at, std::move(prepared));
		},
		options.cancelled,
		[](std::string_view answer) {
			NamesWrite unused;
			return unpack(answer, unused);
		},
		&limits);
	if (!all_asked) {
		result.cancelled = true;
		for (size_t at = 0; at < todo.size(); ++at)
			if (!answered[at]) remove_leftover(at);
	}
	return result;
}

}  // namespace arietta
