// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/loudness_job.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include "library/probe.h"
#include "library/probe_pool.h"

namespace arietta {

MeasureResult measure_library(Library& library, const MeasureOptions& options) {
	const auto started = std::chrono::steady_clock::now();
	MeasureResult result;
	std::vector<Library::LoudnessJob> jobs = library.loudness_work(options.again);
	if (!options.again && !options.passed_over.empty())
		std::erase_if(jobs, [&](const Library::LoudnessJob& job) {
			return std::any_of(job.tracks.begin(), job.tracks.end(), [&](const TrackRow& t) { return options.passed_over.count(t.id) > 0; });
		});
	MeasureProgress progress;
	progress.albums = jobs.size();
	// One question per track, album after album, so that an album's tracks are done close together.
	struct Place {
		size_t job, track;
	};
	std::vector<std::string> questions;
	std::vector<double> limits;
	std::vector<Place> places;
	for (size_t j = 0; j < jobs.size(); ++j)
		for (size_t t = 0; t < jobs[j].tracks.size(); ++t) {
			questions.push_back(loudness_question(jobs[j].tracks[t].ref()));
			// A track that takes longer to measure than to play is stuck (the slowest kind,
			// DST on a slow machine, still goes several times faster).
			limits.push_back(180.0 + jobs[j].tracks[t].seconds);
			places.push_back({j, t});
		}
	progress.tracks = questions.size();
	const auto report = [&] {
		if (options.progress) options.progress(progress);
	};
	report();
	if (questions.empty()) return result;

	std::vector<std::vector<LoudnessResult>> measured(jobs.size());
	std::vector<size_t> left(jobs.size());
	for (size_t j = 0; j < jobs.size(); ++j) {
		measured[j].resize(jobs[j].tracks.size());
		left[j] = jobs[j].tracks.size();
	}
	// An album is written down when its last track is in: its loudness is that of its tracks taken
	// together, its highest sample the highest of theirs.
	const auto took = [&](size_t i, LoudnessResult&& r) {
		const Place at = places[i];
		const TrackRow& track = jobs[at.job].tracks[at.track];
		if (r.ok) {
			++result.tracks;
			result.music_seconds += r.seconds;
		} else {
			result.problems.emplace_back(track.ref().label(), r.problem.empty() ? "could not be measured" : r.problem);
			result.failed.push_back(track.id);
		}
		progress.current = track.title;
		++progress.tracks_done;
		measured[at.job][at.track] = std::move(r);
		if (--left[at.job] == 0) {
			std::vector<const std::vector<float>*> pieces;
			std::vector<Library::TrackLoudness> rows;
			double peak = 0;
			// A track that could not be measured is not measured silence: its own loudness stays
			// unknown, so the album is to be measured still (its loudness from the others is kept).
			for (size_t t = 0; t < jobs[at.job].tracks.size(); ++t) {
				const LoudnessResult& one = measured[at.job][t];
				rows.push_back({jobs[at.job].tracks[t].id, one.lufs, one.true_peak, one.ok, jobs[at.job].tracks[t].seconds});
				if (!one.ok) continue;
				pieces.push_back(&one.blocks);
				peak = std::max(peak, one.true_peak);
			}
			library.store_loudness(rows, LoudnessMeter::integrated(pieces), peak);
			measured[at.job].clear();
			measured[at.job].shrink_to_fit();
			++result.albums;
			++progress.albums_done;
		}
		report();
	};

	ProbePool::Options pool_options;
	pool_options.helper = options.helper;
	pool_options.workers = options.workers != 0 ? options.workers : std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
	ProbePool pool(pool_options);
	result.isolated = pool.isolated();
	bool complete = true;
	if (pool.isolated()) {
		complete = pool.ask_all(
			questions,
			[&](size_t i, std::string&& answer, const std::string& problem) {
				LoudnessResult r;
				if (!problem.empty()) r.problem = problem == "reading this file made the reader crash" ? "measuring this track made the helper crash"
				                                  : problem == "reading this file took too long" ? "measuring this track took too long"
				                                  : problem;
				else unpack(answer, r);
				took(i, std::move(r));
			},
			options.cancelled,
			[](std::string_view answer) {
				LoudnessResult r;
				return unpack(answer, r);
			},
			&limits);
	} else {
		// No helper: measured here. A file that crashes its decoder then crashes this program.
		for (size_t i = 0; i < questions.size() && complete; ++i) {
			const Place at = places[i];
			LoudnessResult r = measure_loudness(jobs[at.job].tracks[at.track].ref(), options.cancelled);
			if (options.cancelled && options.cancelled()) complete = false;
			else took(i, std::move(r));
		}
	}
	result.cancelled = !complete;
	library.tidy();
	result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	return result;
}

}  // namespace arietta
