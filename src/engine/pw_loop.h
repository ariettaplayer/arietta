// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A PipeWire loop on a thread of its own that can be stopped at any time after it was started.
// Before 1.6.12 PipeWire lost a stop that came while the thread was only just beginning (it looked
// whether the thread is in the loop, and told it nothing where it was not yet), and whoever stopped
// it waited for that thread for ever. So the thread is waited for here until it is in its loop,
// which PipeWire says where it is asked to ("thread-loop.start-signal").
#include <pipewire/pipewire.h>

namespace arietta {

inline pw_thread_loop* new_thread_loop(const char* name) {
	const spa_dict_item items[] = {{"thread-loop.start-signal", "true"}};
	const spa_dict props = SPA_DICT_INIT(items, 1);
	return pw_thread_loop_new(name, &props);
}

// Starts a loop made by new_thread_loop() and returns once its thread is in it.
inline void start_thread_loop(pw_thread_loop* loop) {
	pw_thread_loop_lock(loop);
	if (pw_thread_loop_start(loop) >= 0) pw_thread_loop_timed_wait(loop, 5);
	pw_thread_loop_unlock(loop);
}

}  // namespace arietta
