// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Recording from an ALSA capture device (capture.h).
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/capture.h"

typedef struct _snd_pcm snd_pcm_t;

namespace arietta {

class DeviceReservation;

class AlsaCapture final : public Capture {
public:
	// `device`: ALSA's name for it; `name`: for people.
	// `reserve`: where the sound system holds the device, ask it to let go of its card (as the
	// direct output does). Not while the output being tested goes through that sound system: it
	// would let go of the whole card, the output too.
	AlsaCapture(std::string device, std::string name, bool reserve = true);
	~AlsaCapture() override;
	bool start(uint32_t rate, uint32_t channels, const ChannelLayout& layout, double longest, std::string* error) override;
	Recording stop() override;
	std::string name() const override;

private:
	void read();
	std::string device_, name_;
	bool reserve_ = true;
	snd_pcm_t* pcm_ = nullptr;
	int format_ = 0;                  // snd_pcm_format_t
	unsigned long period_ = 0;
	std::unique_ptr<DeviceReservation> reservation_;
	std::thread reader_;
	std::atomic<bool> stop_{false};
	std::mutex mutex_;
	Recording recording_;
	size_t most_ = 0;
};

// The capture devices of the computer's cards.
std::vector<DeviceCaps> list_alsa_inputs();

}  // namespace arietta
