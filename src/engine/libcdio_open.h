// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The one way a drive, or an image of a disc, is opened through libcdio (cd_drive.cpp,
// rip_drive.cpp). Several threads do it: the one that watches the drives, the player's, the
// ripper's. libcdio up to 2.3 (Debian 13, Ubuntu 26.04 and Fedora 44 have such) is not made for
// that; 2.4.0 mended both of these:
// - Its reader of cue sheets takes each line apart with strtok, which keeps one place in the text
//   for the whole program. Two images opened at the same moment were read on in each other's
//   lines, and a disc that was there was refused. So images are opened one at a time.
// - It ends the program (an assertion) where two threads have something to say in its log at the
//   same moment, if only that a drive cannot be opened. What lies below the log's level never gets that
//   far, so the level is raised to errors: Arietta shows nothing less, and only images give any.
#include <cdio/cdio.h>
#include <cdio/logging.h>

#include <cstdio>
#include <mutex>
#include <string>

namespace arietta {

// libcdio says what it thinks of every drive it opens on the terminal; only its errors are kept.
inline void keep_libcdio_quiet() {
	static std::once_flag once;
	std::call_once(once, [] {
		cdio_loglevel_default = CDIO_LOG_ERROR;
		cdio_log_set_handler([](cdio_log_level_t level, const char* message) {
			if (level >= CDIO_LOG_ERROR && message) std::fprintf(stderr, "arietta: libcdio: %s\n", message);
		});
	});
}

// A cue sheet, which stands for a drive in the tests and in pictures of the app.
inline bool is_disc_image(const std::string& device) {
	return device.size() > 4 && (device.compare(device.size() - 4, 4, ".cue") == 0 || device.compare(device.size() - 4, 4, ".CUE") == 0);
}

// Null where it cannot be opened. A drive may take seconds to answer, so drives do not wait for each other.
inline CdIo_t* open_through_libcdio(const std::string& device) {
	keep_libcdio_quiet();
	if (!is_disc_image(device)) return cdio_open(device.c_str(), DRIVER_DEVICE);
	static std::mutex one_at_a_time;
	std::lock_guard lock(one_at_a_time);
	return cdio_open(device.c_str(), DRIVER_BINCUE);
}

}  // namespace arietta
