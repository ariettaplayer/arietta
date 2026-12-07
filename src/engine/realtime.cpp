// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/realtime.h"

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>

#if ARIETTA_HAVE_SDBUS
#include <systemd/sd-bus.h>
#endif

namespace arietta {

std::string make_thread_realtime(int wanted_priority) {
	sched_param priority{};
	priority.sched_priority = wanted_priority;
	if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) == 0) return "FIFO " + std::to_string(wanted_priority);
#if ARIETTA_HAVE_SDBUS
	const char* const service = "org.freedesktop.RealtimeKit1";
	const char* const path = "/org/freedesktop/RealtimeKit1";
	sd_bus* bus = nullptr;
	if (sd_bus_open_system(&bus) < 0) return {};
	std::string how;
	int32_t most = 0;
	int64_t longest = 0;
	if (sd_bus_get_property_trivial(bus, service, path, service, "MaxRealtimePriority", nullptr, 'i', &most) >= 0 &&
	    sd_bus_get_property_trivial(bus, service, path, service, "RTTimeUSecMax", nullptr, 'x', &longest) >= 0 && most > 0) {
		// The broker only helps a process that has bound itself not to hog the processor: a real-time
		// thread that runs longer than this without a pause is stopped by the kernel. Ours sleeps
		// between pieces of a few milliseconds of work.
		rlimit limit{};
		if (getrlimit(RLIMIT_RTTIME, &limit) == 0 && longest > 0 && (limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur > (rlim_t)longest)) {
			limit.rlim_cur = (rlim_t)longest;
			if (limit.rlim_max == RLIM_INFINITY || limit.rlim_max > (rlim_t)longest) limit.rlim_max = (rlim_t)longest;
			setrlimit(RLIMIT_RTTIME, &limit);
		}
		const auto asked = (uint32_t)std::min<int32_t>(most, wanted_priority);
		const auto thread = (uint64_t)syscall(SYS_gettid);
		sd_bus_error error = SD_BUS_ERROR_NULL;
		if (sd_bus_call_method(bus, service, path, service, "MakeThreadRealtime", &error, nullptr, "tu", thread, asked) >= 0)
			how = "RealtimeKit, priority " + std::to_string(asked);
		sd_bus_error_free(&error);
	}
	sd_bus_close(bus);
	sd_bus_unref(bus);
	return how;
#else
	return {};
#endif
}

}  // namespace arietta
