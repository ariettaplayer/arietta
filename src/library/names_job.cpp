// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/names_job.h"

#include <cstdlib>
#include <filesystem>
#include <system_error>

#include "engine/numbers.h"
#include "library/probe.h"
#include "library/probe_pool.h"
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

// Whatever a helper that did not come to its end left beside the file.
void remove_leftover(const std::string& path) {
	std::error_code ec;
	const fs::path real = fs::canonical(fs::path(path), ec);
	if (ec) return;
	fs::remove(working_copy_name(real.generic_string()), ec);
}

}  // namespace

NamesResult names_plan(Library& library, int64_t album, int64_t track, Written what) {
	NamesResult plan;
	for (const Library::NamesWork& work : work_of(library, what, album, track)) {
		std::string why = work.why_not;
		if (why.empty() && !takes_names(work.path, &why)) {
			// `why` says it.
		} else if (why.empty()) {
			const std::vector<std::string> missing = names_missing(work.path, changes_of(work), &why);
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
	const std::vector<Library::NamesWork> all = work_of(library, options.what, album, track);
	std::vector<const Library::NamesWork*> todo;
	for (const Library::NamesWork& work : all) {
		if (!work.why_not.empty()) result.kept.emplace_back(work.path, work.why_not);
		else if (!work.names.empty()) todo.push_back(&work);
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
					else library.uncorrect(id, field, true);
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
	for (const auto* t : todo) pool_options.write_in.push_back(std::filesystem::path(t->path).parent_path().generic_string());   // the copies beside the files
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

	std::vector<std::string> questions;
	std::vector<double> limits;
	for (const Library::NamesWork* work : todo) {
		questions.push_back(names_question(work->path, changes_of(*work)));
		// A copy is written and two files are decoded: time by the file's length, with a slow disk in mind.
		std::error_code ec;
		const auto size = fs::file_size(work->path, ec);
		limits.push_back(options.seconds_per_file > 0 ? options.seconds_per_file : 180.0 + (ec ? 0.0 : (double)size / (1 << 20)));
	}
	std::vector<bool> answered(todo.size(), false);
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
				remove_leftover(todo[at]->path);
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
			if (!answered[at]) remove_leftover(todo[at]->path);
	}
	return result;
}

}  // namespace arietta
