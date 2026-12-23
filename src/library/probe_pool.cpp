// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/probe_pool.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <mutex>
#include <thread>

#include "engine/helper_process.h"
#include "library/probe.h"

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kLargestAnswer = 64u << 20;

struct Worker {
	HelperProcess helper;              // requests go in, answers come out
	long job = -1;                     // the place in the list of the file it is reading; -1: idle
	std::string answer;                // what has arrived of the answer so far
	Clock::time_point since;
};

void stop(Worker& w, bool kill_it) {
	w.helper.stop(kill_it);
	w.job = -1;
	w.answer.clear();
}

bool ask(Worker& w, const std::string& path) {
	const auto size = (uint32_t)path.size();
	const char head[4] = {(char)size, (char)(size >> 8), (char)(size >> 16), (char)(size >> 24)};
	return w.helper.send(head, 4) && w.helper.send(path.data(), path.size());
}

// A helper that writes is told first where (a message it does not answer: byte 6 and the folders,
// each ended by a zero byte), and confines itself to those before it reads anything.
bool start(Worker& w, const std::string& helper, const std::vector<std::string>& write_in) {
	w.job = -1;
	w.answer.clear();
	if (write_in.empty()) return w.helper.start(helper);
	std::string where = "\x06";
	for (const std::string& f : write_in) where += f + '\0';
	return w.helper.start(helper, {"--writes"}) && ask(w, where);
}

// The length the answer says it has, once its first four bytes are there.
size_t promised(const std::string& answer) {
	return (size_t)(unsigned char)answer[0] | (size_t)(unsigned char)answer[1] << 8 | (size_t)(unsigned char)answer[2] << 16 | (size_t)(unsigned char)answer[3] << 24;
}

FileRecord failed(const std::string& why) {
	FileRecord record;
	record.problem = why;
	return record;
}

}  // namespace

struct ProbePool::Impl {
	Options options;
	std::vector<Worker> workers;
	bool isolated = false;
};

std::string default_probe_path() { return default_helper_path(); }

ProbePool::ProbePool(const Options& options) : impl_(std::make_unique<Impl>()) {
	impl_->options = options;
	if (impl_->options.helper.empty()) impl_->options.helper = default_probe_path();
	unsigned count = options.workers;
	if (count == 0) count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
	impl_->workers.resize(count);
	// One question to see that the helper is there and speaks our language: a file that does not exist.
	Worker& first = impl_->workers[0];
	if (start(first, impl_->options.helper, impl_->options.write_in) && ask(first, "/")) {
		const Clock::time_point until = Clock::now() + std::chrono::seconds(10);
		std::string answer;
		for (;;) {
			const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
			if (left <= 0) break;
			HelperProcess::wait_any({&first.helper}, (int)std::min<long long>(left, 200));
			char buffer[4096];
			const long n = first.helper.take(buffer, sizeof buffer);
			if (n < 0) continue;
			if (n == 0) break;
			answer.append(buffer, (size_t)n);
			if (answer.size() >= 4 && answer.size() >= 4 + promised(answer)) {
				FileRecord record;
				impl_->isolated = unpack(std::string_view(answer).substr(4, promised(answer)), record);
				break;
			}
		}
	}
	if (!impl_->isolated) stop(first, true);
}

ProbePool::~ProbePool() {
	for (Worker& w : impl_->workers) stop(w, w.job >= 0);      // an idle helper ends by itself when its input closes
}

bool ProbePool::isolated() const { return impl_->isolated; }

const char* const kNoReader = "no reader could be started";

bool ProbePool::run(const std::vector<std::string>& paths, const std::function<void(size_t, FileRecord&&)>& done, const std::function<bool()>& cancelled) {
	if (!impl_->isolated) {
		for (size_t i = 0; i < paths.size(); ++i) {
			if (cancelled && cancelled()) return false;
			done(i, probe_file(paths[i]));
		}
		return true;
	}
	// The helpers are kept busy by a thread of its own, and what they have read waits here for the
	// caller's: done() may take its time (the scanner writes a hundred files into the library), and
	// with one thread for both every helper stood still meanwhile.
	constexpr size_t kMostWaiting = 256;
	struct Read {
		size_t index;
		FileRecord record;
	};
	std::mutex mutex;
	std::condition_variable came, room;
	std::deque<Read> waiting;             // these four under the mutex
	bool over = false, complete = false;
	std::exception_ptr fault;
	std::atomic<bool> stop{false};
	std::thread asking([&] {
		bool all = false;
		std::exception_ptr what;
		try {
			all = ask_all(
				paths,
				[&](size_t i, std::string&& answer, const std::string& problem) {
					FileRecord record;
					// Nobody could be started: read here rather than not at all.
					if (problem == kNoReader) record = probe_file(paths[i]);
					else if (!problem.empty()) record = failed(problem == "the question is too long" ? "the file's name is too long" : problem);
					else unpack(answer, record);
					std::unique_lock lock(mutex);
					room.wait(lock, [&] { return waiting.size() < kMostWaiting || stop.load(); });
					if (stop.load()) return;
					waiting.push_back({i, std::move(record)});
					came.notify_one();
				},
				[&] { return stop.load(); },
				[](std::string_view answer) {
					FileRecord record;
					return unpack(answer, record);
				});
		} catch (...) {
			what = std::current_exception();
		}
		std::lock_guard lock(mutex);
		complete = all;
		fault = what;
		over = true;
		came.notify_one();
	});
	// However this ends (done() may throw), the thread ends first.
	struct Ending {
		std::thread& thread;
		std::mutex& mutex;
		std::condition_variable& room;
		std::atomic<bool>& stop;
		~Ending() {
			{
				std::lock_guard lock(mutex);
				stop = true;
			}
			room.notify_all();
			thread.join();
		}
	} ending{asking, mutex, room, stop};
	for (;;) {
		if (cancelled && cancelled()) return false;
		std::deque<Read> now;
		{
			std::unique_lock lock(mutex);
			came.wait_for(lock, std::chrono::milliseconds(100), [&] { return !waiting.empty() || over; });
			now.swap(waiting);
			if (now.empty() && over) {
				if (fault) std::rethrow_exception(fault);
				return complete;
			}
		}
		room.notify_one();
		for (Read& read : now) {
			if (cancelled && cancelled()) return false;
			done(read.index, std::move(read.record));
		}
	}
}

bool ProbePool::ask_all(const std::vector<std::string>& questions, const Answer& done, const std::function<bool()>& cancelled, const std::function<bool(std::string_view)>& valid,
                        const std::vector<double>* seconds) {
	if (!impl_->isolated) {
		for (size_t i = 0; i < questions.size(); ++i) done(i, {}, kNoReader);
		return true;
	}
	const auto limit_of = [&](size_t job) {
		const double s = seconds && job < seconds->size() && (*seconds)[job] > 0 ? (*seconds)[job] : impl_->options.seconds_per_file;
		return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s));
	};
	size_t next = 0, finished = 0;
	while (finished < questions.size()) {
		if (cancelled && cancelled()) {
			for (Worker& w : impl_->workers)
				if (w.job >= 0) stop(w, true);
			return false;
		}
		// Work for everyone who is free.
		for (Worker& w : impl_->workers) {
			if (w.job >= 0 || next >= questions.size()) continue;
			if (!w.helper.running() && !start(w, impl_->options.helper, impl_->options.write_in)) continue;
			const size_t job = next++;
			if (questions[job].empty() || questions[job].size() > 65536) {
				done(job, {}, "the question is too long");
				++finished;
				continue;
			}
			if (!ask(w, questions[job])) {
				stop(w, true);
				done(job, {}, "the reader could not be asked");
				++finished;
				continue;
			}
			w.job = (long)job;
			w.since = Clock::now();
		}
		std::vector<HelperProcess*> waiting;
		std::vector<Worker*> who;
		for (Worker& w : impl_->workers)
			if (w.job >= 0) {
				waiting.push_back(&w.helper);
				who.push_back(&w);
			}
		if (waiting.empty()) {
			if (next >= questions.size()) break;
			for (; next < questions.size(); ++next, ++finished) done(next, {}, kNoReader);
			break;
		}
		HelperProcess::wait_any(waiting, 200);
		const Clock::time_point now = Clock::now();
		for (size_t i = 0; i < waiting.size(); ++i) {
			Worker& w = *who[i];
			const auto job = (size_t)w.job;
			char buffer[65536];
			const long n = w.helper.take(buffer, sizeof buffer);
			if (n >= 0) {
				if (n == 0) {
					// The helper is gone in the middle of its work.
					stop(w, true);
					done(job, {}, "reading this file made the reader crash");
					++finished;
					continue;
				}
				w.answer.append(buffer, (size_t)n);
				if (w.answer.size() < 4) continue;
				const size_t length = promised(w.answer);
				if (length > kLargestAnswer) {
					stop(w, true);
					done(job, {}, "the reader's answer for this file makes no sense");
					++finished;
					continue;
				}
				if (w.answer.size() < 4 + length) continue;
				std::string answer;
				const bool good = w.answer.size() == 4 + length && (!valid || valid(std::string_view(w.answer).substr(4)));
				if (good) {
					answer = w.answer.substr(4);
					w.job = -1;
					w.answer.clear();
					done(job, std::move(answer), {});
				} else {
					stop(w, true);
					done(job, {}, "the reader's answer for this file makes no sense");
				}
				++finished;
			} else if (now - w.since > limit_of(job)) {
				stop(w, true);
				done(job, {}, "reading this file took too long");
				++finished;
			}
		}
	}
	return true;
}

}  // namespace arietta
