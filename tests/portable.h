// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the tests need from the system and ask differently on each.
#include <cstdlib>
#include <ctime>
#include <string>
#ifdef _WIN32
#include <stdlib.h>
#else
#include <unistd.h>
#endif

namespace arietta::test_system {

// Whether a file protected against writing can be written all the same by this user (root on
// POSIX systems; on Windows a read-only file is read-only to everybody).
inline bool above_protection() {
#ifdef _WIN32
	return false;
#else
	return ::geteuid() == 0;
#endif
}

// A path from the top of the disk: "/music/a.flac" on POSIX systems, "C:/music/a.flac" on Windows.
inline std::string from_top(const std::string& path) {
#ifdef _WIN32
	return "C:" + path;
#else
	return path;
#endif
}

// The listener's clock: `zone` as both kinds of system read it (a name of three letters or more,
// then how many hours it is behind: "UTC0", "AHD-1" is an hour ahead).
inline void set_time_zone(const char* zone) {
#ifdef _WIN32
	_putenv_s("TZ", zone);
	_tzset();
#else
	setenv("TZ", zone, 1);
	tzset();
#endif
}

// A variable of the environment set (for every call after it, as setenv does).
inline void set_variable(const char* name, const char* value) {
#ifdef _WIN32
	_putenv_s(name, value);
#else
	setenv(name, value, 1);
#endif
}

// A variable of the environment taken away.
inline void unset_variable(const char* name) {
#ifdef _WIN32
	_putenv_s(name, "");
#else
	unsetenv(name);
#endif
}

}  // namespace arietta::test_system
