// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A device whose sample formats, channel counts and rates depend on each other, as a USB device
// with several alternate settings has them (the kernel's snd-usb-audio narrows format, channels
// and rate together, by what any one of its settings has). An ALSA plugin can only list the three
// independently, so what the stand-in device (fake_alsa_device.h) lists is narrowed here: while an
// AltSettings lives, the calls below answer -EINVAL where what is asked for, together with what is
// already chosen in the parameters, fits none of the settings, and pass everything else on to ALSA.
// (They stand in front of alsa-lib's own for the whole program: include this in one source only.)
#include <algorithm>
#include <cerrno>
#include <mutex>
#include <vector>

#include <alsa/asoundlib.h>
#include <dlfcn.h>

struct AltSetting {
	std::vector<snd_pcm_format_t> formats;
	std::vector<unsigned> channels, rates;
};

struct AltSettings {
	static std::vector<AltSetting>& now() {
		static std::vector<AltSetting> settings;
		return settings;
	}
	explicit AltSettings(std::vector<AltSetting> settings) { now() = std::move(settings); }
	~AltSettings() { now().clear(); }

	// Whether what these parameters still allow holds anything one of the settings has.
	static bool fit(const snd_pcm_hw_params_t* hw) {
		if (now().empty()) return true;
		snd_pcm_format_mask_t* formats;
		snd_pcm_format_mask_alloca(&formats);
		snd_pcm_hw_params_get_format_mask(const_cast<snd_pcm_hw_params_t*>(hw), formats);
		unsigned cmin = 0, cmax = 0, rmin = 0, rmax = 0;
		int dir = 0;
		snd_pcm_hw_params_get_channels_min(hw, &cmin);
		snd_pcm_hw_params_get_channels_max(hw, &cmax);
		snd_pcm_hw_params_get_rate_min(hw, &rmin, &dir);
		snd_pcm_hw_params_get_rate_max(hw, &rmax, &dir);
		return std::any_of(now().begin(), now().end(), [&](const AltSetting& s) {
			return std::any_of(s.formats.begin(), s.formats.end(), [&](snd_pcm_format_t f) { return snd_pcm_format_mask_test(formats, f); }) &&
			       std::any_of(s.channels.begin(), s.channels.end(), [&](unsigned c) { return c >= cmin && c <= cmax; }) &&
			       std::any_of(s.rates.begin(), s.rates.end(), [&](unsigned r) { return r >= rmin && r <= rmax; });
		});
	}
	// set(params) tried on a copy: 0, or why not.
	template <class Set>
	static int tried(const snd_pcm_hw_params_t* hw, Set set) {
		snd_pcm_hw_params_t* copy;
		snd_pcm_hw_params_alloca(&copy);
		snd_pcm_hw_params_copy(copy, hw);
		const int err = set(copy);
		return err < 0 ? err : fit(copy) ? 0 : -EINVAL;
	}
};

#define ARIETTA_REAL_ALSA(name) static const auto real = reinterpret_cast<decltype(&name)>(dlsym(RTLD_NEXT, #name))

extern "C" {
int snd_pcm_hw_params_set_format(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, snd_pcm_format_t v) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_format);
	const int err = AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v); });
	return err < 0 ? err : real(pcm, hw, v);
}
int snd_pcm_hw_params_set_channels(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, unsigned v) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_channels);
	const int err = AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v); });
	return err < 0 ? err : real(pcm, hw, v);
}
int snd_pcm_hw_params_set_rate(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, unsigned v, int dir) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_rate);
	const int err = AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v, dir); });
	return err < 0 ? err : real(pcm, hw, v, dir);
}
// (A test is the same without the setting: alsa-lib's own set the value in a copy too.)
int snd_pcm_hw_params_test_format(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, snd_pcm_format_t v) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_format);
	return AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v); });
}
int snd_pcm_hw_params_test_channels(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, unsigned v) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_channels);
	return AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v); });
}
int snd_pcm_hw_params_test_rate(snd_pcm_t* pcm, snd_pcm_hw_params_t* hw, unsigned v, int dir) {
	ARIETTA_REAL_ALSA(snd_pcm_hw_params_set_rate);
	return AltSettings::tried(hw, [&](snd_pcm_hw_params_t* c) { return real(pcm, c, v, dir); });
}
}
