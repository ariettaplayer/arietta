// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A system Arietta has no sound output for yet (system_audio.h): it offers nothing, and says so.
#include "engine/system_audio.h"
#include "engine/capture.h"

#include "engine/device_check.h"
#include "engine/output_report.h"

namespace arietta {

namespace {
const char* const kNone = "Arietta has no sound output for this system yet";
}

std::string route_kind(Route route) { return route == Route::Shared ? "shared" : route == Route::Direct ? "direct" : "asio"; }

bool route_of(const std::string& kind, Route& route) {
	if (kind == "shared") route = Route::Shared;
	else if (kind == "direct") route = Route::Direct;
	else return false;
	return true;
}

std::string route_words(Route route) {
	return route == Route::Shared ? "Shared with other programs" : route == Route::Direct ? "Directly and exclusively" : "Through an ASIO® driver (Windows only)";
}

std::string sound_system_name() { return "none"; }

std::string route_option(Route route) { return route == Route::Shared ? "--target" : route == Route::Direct ? "--direct" : "--asio"; }

std::vector<DeviceCaps> list_outputs(Route, std::string* why) {
	if (why) *why = kNone;
	return {};
}

DeviceCaps direct_way(const std::string&) { return {}; }

std::string output_id_now(Route, const std::string& id, const std::string&) { return id; }

std::unique_ptr<Output> open_output(Route, const std::string&, const OutputOptions&, std::string* why) {
	if (why) *why = kNone;
	return nullptr;
}

std::vector<std::string> system_lines() { return {"System: one Arietta has no sound output for"}; }

std::string output_details(Route, const std::string&) { return std::string(kNone) + "\n"; }

// The kernel's view of a card is a Linux matter: the check goes by what the output says.
std::string kernel_device_of(Route, const std::string&) { return {}; }
std::string kernel_params_now(const std::string&) { return {}; }

std::unique_ptr<Capture> open_capture(Route, const std::string&, const std::string&, std::string* why) {
	if (why) *why = "recording what comes back is not done on this system";
	return nullptr;
}

bool has_monitor(Route) { return false; }

std::vector<DeviceCaps> list_inputs() { return {}; }

}  // namespace arietta
