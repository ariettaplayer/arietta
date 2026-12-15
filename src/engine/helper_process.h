// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A program started to work for this one (arietta-probe: the library's reader, probe_pool.h, and
// the emulator of game music, game_music.h): what is sent to it arrives on its input, what it
// writes to its output comes back here, what it says on its error output goes nowhere. It has no
// window of its own. What differs from system to system: helper_process_posix.cpp,
// helper_process_windows.cpp.
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace arietta {

class HelperProcess {
public:
	HelperProcess();
	~HelperProcess();
	HelperProcess(HelperProcess&&) noexcept;
	HelperProcess& operator=(HelperProcess&&) noexcept;

	// `arguments` after the program's own name.
	bool start(const std::string& program, const std::vector<std::string>& arguments = {});
	bool running() const;
	// All of it, or false (the helper is gone).
	bool send(const void* data, size_t size);
	// What it has written: up to `n` bytes, how many; 0 when it is gone (its output closed and
	// everything taken); -1 when nothing has come yet.
	long take(char* to, size_t n);
	// Ends it: by force, or (`kill` false) by closing its input and waiting until it has gone,
	// which a helper does when its input ends (two seconds at most: then by force).
	void stop(bool kill);

	// What it has written and has not been taken yet, as far as this process holds it.
	size_t waiting() const;

	// Waits until one of them has something to take or is gone, `timeout_ms` at most.
	static void wait_any(const std::vector<HelperProcess*>& helpers, int timeout_ms);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// The path of the program that runs (where its helpers are looked for); empty if not known.
std::string own_program_path();

// Where the helper is: what ARIETTA_PROBE names, or the file "arietta-probe" beside the running
// program, or the name alone (to be found on the PATH).
std::string default_helper_path();

}  // namespace arietta
