// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Windows' ways to its sound devices (system_audio.h): WASAPI shared, through Windows' audio
// engine, and WASAPI exclusive, to the device alone.
#include "engine/system_audio.h"
#include "engine/capture.h"

#include "engine/device_check.h"
#include "engine/output_report.h"
#include "engine/wasapi_output.h"

#include <windows.h>

#include <cstdio>

namespace arietta {

std::string route_kind(Route route) { return route == Route::Shared ? "wasapi" : "wasapi-exclusive"; }

bool route_of(const std::string& kind, Route& route) {
	if (kind == "wasapi" || kind == "shared") route = Route::Shared;
	else if (kind == "wasapi-exclusive" || kind == "direct") route = Route::Direct;
	else return false;
	return true;
}

std::string route_words(Route route) {
	return route == Route::Shared ? "Through Windows' audio engine, shared with other programs" : "Directly and exclusively (WASAPI exclusive mode)";
}

std::string sound_system_name() { return "Windows' audio engine (WASAPI)"; }

std::string route_option(Route route) { return route == Route::Shared ? "--target" : "--direct"; }

std::vector<DeviceCaps> list_outputs(Route route, std::string* why) { return list_wasapi_outputs(route == Route::Direct, why); }

std::string output_id_now(Route, const std::string& id, const std::string&) { return id; }

std::unique_ptr<Output> open_output(Route route, const std::string& id, const OutputOptions& options, std::string*) {
	auto out = std::make_unique<WasapiOutput>(id, route == Route::Direct);
	out->set_allow_dop(options.allow_dop);
	out->set_dop_only(options.dop_only);
	out->set_dop_trust_virtual(options.trust_virtual);
	out->set_lead_in(options.lead_in);
	return out;
}

std::vector<std::string> system_lines() {
	// The version as the system itself has it (GetVersionEx says what the program's manifest
	// claims to know of, not what runs), and the processor: no computer's name.
	std::string version = "Windows";
	using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
	if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
		if (auto get = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))) {
			OSVERSIONINFOW info{};
			info.dwOSVersionInfoSize = sizeof info;
			if (get(&info) == 0) {
				char text[96];
				std::snprintf(text, sizeof text, "Windows %lu.%lu, build %lu", info.dwMajorVersion, info.dwMinorVersion, info.dwBuildNumber);
				version = text;
			}
		}
	SYSTEM_INFO si{};
	GetNativeSystemInfo(&si);
	const char* arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x86-64" : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "ARM64" : "another processor";
	return {"System: " + version + " (" + arch + ")"};
}

std::string output_details(Route, const std::string& id) { return wasapi_report(id); }

// The kernel's view of a card is a Linux matter: the check goes by what the output says.
std::string kernel_device_of(Route, const std::string&) { return {}; }
std::string kernel_params_now(const std::string&) { return {}; }

std::unique_ptr<Capture> open_capture(Route, const std::string&, const std::string&, std::string* why) {
	if (why) *why = "recording what comes back is not done on Windows yet (WASAPI's loopback would be the way)";
	return nullptr;
}

bool has_monitor(Route) { return false; }

std::vector<DeviceCaps> list_inputs() { return {}; }

}  // namespace arietta
