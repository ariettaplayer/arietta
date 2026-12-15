// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Runs the helper processes that read files for the library (see probe.h) and hands out the work.
// The helpers are started by helper_process.h, the one part that differs from system to system.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "library/library.h"

namespace arietta {

class ProbePool {
public:
	struct Options {
		std::string helper;                // the arietta-probe program; empty: default_probe_path()
		unsigned workers = 0;              // how many at once; 0: a few, by the number of processors
		double seconds_per_file = 120;     // a file that takes longer is given up
		std::vector<std::string> write_in; // the folders the helpers may write in (the tag writer's copies beside the
		                                   // files, the converter's folder); none: they write nothing (confine.h)
	};
	explicit ProbePool(const Options& options);
	~ProbePool();
	ProbePool(const ProbePool&) = delete;
	ProbePool& operator=(const ProbePool&) = delete;

	// True if helpers run. If the helper program cannot be started, files are read in this process
	// instead: the library still works, but a file that crashes its reader then crashes the caller.
	bool isolated() const;

	// Reads every file. `done` gets each record with the file's place in `paths`, in the order the
	// answers come, from the calling thread. A file whose reader died or hung gets a record that
	// says so. Returns false if `cancelled` said yes before all were read.
	bool run(const std::vector<std::string>& paths, const std::function<void(size_t, FileRecord&&)>& done, const std::function<bool()>& cancelled = {});

	// The same for any question the helper understands (probe.h): each goes to a helper as it is,
	// and the bytes of its answer come back with the question's place, from the calling thread.
	// `problem` is empty unless the helper died, took longer than `seconds` allows for that
	// question (the pool's own limit where not given), or answered what `valid` does not accept;
	// the answer is then empty. Only with helpers: without them (isolated() is false) nothing is
	// asked and every question comes back with a problem.
	using Answer = std::function<void(size_t, std::string&&, const std::string& problem)>;
	bool ask_all(const std::vector<std::string>& questions, const Answer& done, const std::function<bool()>& cancelled = {},
	             const std::function<bool(std::string_view)>& valid = {}, const std::vector<double>* seconds = nullptr);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// The problem a question comes back with when there was no helper to put it to (none could be
// started any more): the caller may then do the work itself.
extern const char* const kNoReader;

// Where the helper is: what ARIETTA_PROBE names, or the file "arietta-probe" beside the running
// program, or the name alone (to be found on the PATH).
std::string default_probe_path();

}  // namespace arietta
