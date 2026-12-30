// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The device behind "the system's default output": the one an output's stream is led to. As a rule
// that is what the system calls its default, but not where the listener has moved Arietta to
// another device in the desktop's volume mixer (the session manager keeps that for the next start),
// and it may be another at any moment. Only the output knows, while it has a stream. So whoever
// opens outputs, one after the other, keeps one of these and gives it to each of them.
#include <mutex>
#include <string>
#include <utility>

namespace arietta {

class DefaultDevice {
public:
	struct Device {
		std::string id, name;   // what the sound system calls it, and what people do
	};
	DefaultDevice() = default;
	explicit DefaultDevice(Device dop_for) : dop_for_(std::move(dop_for)) {}

	// Where the stream leads now. Without an id: there is no stream, or it is linked to nothing yet.
	Device now() const {
		std::lock_guard lock(mutex_);
		return now_;
	}
	// The one device DSD over PCM is allowed for. Without an id: none has been named, and it will
	// be the first a stream is led to.
	Device dop_for() const {
		std::lock_guard lock(mutex_);
		return dop_for_;
	}

	// Whether DSD over PCM may go to this device: the one it is allowed for (this one, from now on, where none
	// had been named). Says nothing of where a stream leads: this may be asked before there is one.
	bool dop_may_go_to(const Device& device) {
		std::lock_guard lock(mutex_);
		if (device.id.empty()) return false;
		if (dop_for_.id.empty()) dop_for_ = device;
		return dop_for_.id == device.id;
	}

	// For the output: its stream leads there; it has none any more.
	void leads_to(Device device, bool dop_allowed) {
		std::lock_guard lock(mutex_);
		if (dop_allowed && dop_for_.id.empty()) dop_for_ = device;
		now_ = std::move(device);
	}
	void left() {
		std::lock_guard lock(mutex_);
		now_ = {};
	}

private:
	mutable std::mutex mutex_;
	Device now_, dop_for_;
};

}  // namespace arietta
