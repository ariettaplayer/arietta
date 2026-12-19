// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Stand-in sound devices that misbehave on purpose (tests/fake_alsa_device.cpp has what they can
// be made to do). A test describes them in ALSA's own words and opens them by name:
//   FakeDevices devices("slow", "pcm.arietta_fake_slow { type arietta_fake  actual_rate 48000 }");
//   AlsaOutput out("arietta_fake_slow");
// While a FakeDevices lives, ALSA reads its configuration as well as the system's own
// (ALSA_CONFIG_PATH, which ALSA looks at anew whenever a device is opened); afterwards as before.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <alsa/asoundlib.h>

#include "test_files.h"

#ifndef ARIETTA_FAKE_ALSA_PLUGIN
#error "the stand-in device's plugin is named by the build (ARIETTA_FAKE_ALSA_PLUGIN)"
#endif

struct FakeDevices {
	std::filesystem::path dir;
	std::string before, config_before;
	bool had = false, had_config = false, set_config = false;

	// A folder of its own each time: ALSA reads its configuration anew only where a file's device,
	// number or time changed, and ext4 gives a file made again at once the number of the one just
	// removed, so a configuration written again in the same second at the same path was not read
	// (GitHub's runners played a format of the time before).
	static std::filesystem::path own_dir(const std::string& name) {
		static int made = 0;
		return test_files::temp_dir() / ("alsa-" + name + "-" + std::to_string(++made));
	}

	FakeDevices(const std::string& name, const std::string& definitions) : dir(own_dir(name)) {
		std::filesystem::remove_all(dir);
		std::filesystem::create_directories(dir);
		const std::string conf = (dir / "devices.conf").generic_string();
		std::ofstream(conf) << "pcm_type.arietta_fake { lib \"" ARIETTA_FAKE_ALSA_PLUGIN "\" }\n" << definitions << "\n";
		if (const char* old = std::getenv("ALSA_CONFIG_PATH")) {
			had = true;
			before = old;
		}
		const std::string system = std::string(snd_config_topdir()) + "/alsa.conf";
		setenv("ALSA_CONFIG_PATH", (system + ":" + conf).c_str(), 1);
	}
	~FakeDevices() {
		if (had) setenv("ALSA_CONFIG_PATH", before.c_str(), 1);
		else unsetenv("ALSA_CONFIG_PATH");
		if (set_config) {
			if (had_config) setenv("XDG_CONFIG_HOME", config_before.c_str(), 1);
			else unsetenv("XDG_CONFIG_HOME");
		}
		std::filesystem::remove_all(dir);
	}
	// A stand-in as ALSA's "default" device. The system's own files (alsa.conf's hook loads
	// /etc/alsa/conf.d, where PipeWire or PulseAudio name themselves the default) are read after
	// the files ALSA_CONFIG_PATH names; last of all comes the listener's own file, so that is
	// where this goes (XDG_CONFIG_HOME, for as long as this lives). Before ALSA is next asked.
	void as_default(const std::string& definition) {
		std::filesystem::create_directories(dir / "config" / "alsa");
		std::ofstream((dir / "config" / "alsa" / "asoundrc").string()) << "pcm.!default " << definition << "\n";
		if (const char* old = std::getenv("XDG_CONFIG_HOME")) {
			had_config = true;
			config_before = old;
		}
		set_config = true;
		setenv("XDG_CONFIG_HOME", (dir / "config").generic_string().c_str(), 1);
	}
	std::string path(const std::string& file) const { return (dir / file).generic_string(); }
};
