// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Recording the monitor of a PipeWire sink (capture.h).
#include <functional>
#include <memory>
#include <string>

#include "engine/capture.h"

struct pw_thread_loop;

namespace arietta {

// Waits on `loop`, locked by the caller, until `done` or `seconds` have passed (whatever signals
// the loop meanwhile); true if done.
bool wait_on_loop(pw_thread_loop* loop, const std::function<bool()>& done, double seconds);

class PwCapture final : public Capture {
public:
	// `sink`: the node name of the sink played to (empty: the default output); `name`: its name
	// for people.
	PwCapture(std::string sink, std::string name);
	~PwCapture() override;
	bool start(uint32_t rate, uint32_t channels, const ChannelLayout& layout, double longest, std::string* error) override;
	Recording stop() override;
	std::string name() const override;

private:
	struct Inner;
	std::string sink_, name_;
	std::unique_ptr<Inner> in_;
};

}  // namespace arietta
