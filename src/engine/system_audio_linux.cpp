// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Linux: PipeWire shared, ALSA's hardware devices directly (system_audio.h). Where PipeWire does
// not run (or runs for screens only and offers no outputs), the shared way is ALSA's default
// device: PulseAudio through its plugin, ALSA's own mixer (dmix) in front of a card, or whatever
// the system's configuration makes of it.
#include "engine/system_audio.h"

#include "engine/alsa_capture.h"
#include "engine/alsa_output.h"
#include "engine/capture.h"
#include "engine/device_check.h"
#include "engine/output_report.h"
#include "engine/pw_capture.h"
#include "engine/pw_devices.h"
#include "engine/pw_output.h"

#include <sys/utsname.h>

#include <fstream>

namespace arietta {

namespace {

// Which sound layer the shared way goes through now, asked anew each time (PipeWire may be
// started or stopped while Arietta runs).
struct Layer {
	bool pipewire = false;
	std::vector<DeviceCaps> outputs;   // PipeWire's outputs, or ALSA's default device alone
	std::string why;                   // why it is not PipeWire, or why there is nothing
};

Layer shared_layer() {
	Layer l;
	std::string pw_why;
	l.outputs = list_pipewire_outputs(&pw_why);
	l.pipewire = !l.outputs.empty();
	if (l.pipewire) return l;
	l.why = (pw_why.empty() ? std::string("PipeWire offers no outputs") : "PipeWire is not there (" + pw_why + ")") + ", so the shared way is ALSA's default device";
	std::string why;
	DeviceCaps d = alsa_default_output(&why);
	if (!why.empty()) l.why += "; " + why;
	else l.outputs = {d};
	return l;
}

bool means_default(const std::string& id) { return id.empty() || id == "default"; }

}  // namespace

std::string route_kind(Route route) { return route == Route::Shared ? "pipewire" : route == Route::Direct ? "alsa" : "asio"; }

namespace {
const char* const kNoAsio = "ASIO® drivers are Windows' (there are none on Linux)";
}

bool route_of(const std::string& kind, Route& route) {
	if (kind == "pipewire") route = Route::Shared;
	else if (kind == "alsa") route = Route::Direct;
	else return false;
	return true;
}

std::string route_words(Route route) {
	if (route == Route::Direct) return "Directly (ALSA), exclusive: nothing else can play on the device meanwhile";
	if (route == Route::Asio) return "Through an ASIO® driver (Windows only)";
	const Layer layer = shared_layer();
	if (layer.pipewire) return "Through the sound system (PipeWire), shared with other programs";
	return "Through ALSA's default device" + (layer.outputs.empty() ? std::string() : ", which leads to " + layer.outputs.front().name) + ", shared with other programs";
}

std::string sound_system_name() { return "PipeWire"; }

std::string route_option(Route route) { return route == Route::Shared ? "--target" : route == Route::Direct ? "--alsa" : "--asio"; }

std::vector<DeviceCaps> list_outputs(Route route, std::string* why) {
	if (route == Route::Direct) return list_alsa_outputs();
	if (route == Route::Asio) {
		if (why) *why = kNoAsio;
		return {};
	}
	Layer layer = shared_layer();
	if (why && layer.outputs.empty()) *why = layer.why;
	return std::move(layer.outputs);
}

DeviceCaps direct_way(const std::string& shared_id) {
	const std::string device = pipewire_alsa_device(means_default(shared_id) ? std::string() : shared_id);
	if (device.empty()) return {};
	DeviceCaps shared = find_pipewire_output(means_default(shared_id) ? std::string() : shared_id);
	if (shared.id.empty() || !shared.hardware || shared.further_part) return {};
	for (DeviceCaps& direct : list_alsa_outputs()) {
		if (alsa_kernel_device(direct.id) != device) continue;
		if (!direct.rates.empty()) return std::move(direct);
		// The sound system has it open, so it cannot be asked itself: what that says of it.
		shared.id = direct.id;
		shared.name = direct.name;
		shared.rates = shared.own_rates;
		shared.is_default = false;
		return shared;
	}
	return {};
}

std::string output_id_now(Route route, const std::string& id, const std::string& name) {
	return route == Route::Direct ? alsa_output_id_now(id, name) : id;
}

std::unique_ptr<Output> open_output(Route route, const std::string& id, const OutputOptions& options, std::string* why) {
	if (route == Route::Asio) {
		if (why) *why = kNoAsio;
		return nullptr;
	}
	if (route == Route::Direct) {
		auto direct = std::make_unique<AlsaOutput>(id);
		direct->set_allow_dop(options.allow_dop);
		direct->set_dop_only(options.dop_only);
		direct->set_trust_plugins(options.trust_virtual);
		direct->set_lead_in(options.lead_in);
		direct->set_trust_clock(options.trust_clock);
		direct->set_card_volume_for_dsd(options.card_volume_for_dsd);
		return direct;
	}
	// The system's default where PipeWire offers nothing: ALSA's default device, as a device that
	// is no card (never reserved, the way behind it named in the path). DSD over PCM that was allowed
	// for one of PipeWire's outputs does not come along: which of ALSA's that is cannot be told.
	if (means_default(id) && !shared_layer().pipewire) {
		auto device = std::make_unique<AlsaOutput>("default");
		device->set_default_device(options.default_device ? options.default_device : std::make_shared<DefaultDevice>());
		device->set_allow_dop(options.allow_dop);
		device->set_dop_only(options.dop_only);
		device->set_trust_plugins(options.trust_virtual);
		device->set_lead_in(options.lead_in);
		device->set_trust_clock(options.trust_clock);
		return device;
	}
	auto stream = std::make_unique<PwOutput>(id == "default" ? std::string() : id);
	stream->set_allow_dop(options.allow_dop);
	stream->set_default_device(options.default_device);
	stream->set_dop_only(options.dop_only);
	stream->set_dop_trust_virtual(options.trust_virtual);
	return stream;
}

std::unique_ptr<Capture> open_capture(Route route, const std::string& output_id, const std::string& device, std::string* why) {
	if (route == Route::Asio) {
		if (why) *why = kNoAsio;
		return nullptr;
	}
	if (!device.empty()) {
		std::string name = device;
		for (const DeviceCaps& c : list_alsa_inputs())
			if (c.id == device) name = c.name;
		return std::make_unique<AlsaCapture>(device, name + " (recording)", route == Route::Direct);
	}
	if (route == Route::Direct) {
		if (why) *why = "a device played to directly has no monitor: name a capture device cabled to it (a digital input, or the card's own loopback)";
		return nullptr;
	}
	const Layer layer = shared_layer();
	if (!layer.pipewire) {
		if (why) *why = layer.why + ", which has no monitor to record from: name a capture device cabled to the output";
		return nullptr;
	}
	// The monitor of the very sink played to, by its own name, also where it is the default.
	std::string sink = means_default(output_id) ? std::string() : output_id, name;
	for (const DeviceCaps& c : layer.outputs)
		if (sink.empty() ? c.is_default : c.id == sink) {
			sink = c.id;
			name = c.name;
		}
	if (sink.empty()) {
		if (why) *why = "PipeWire names no default output";
		return nullptr;
	}
	return std::make_unique<PwCapture>(sink, "PipeWire's monitor of " + (name.empty() ? sink : name));
}

bool has_monitor(Route route) { return route == Route::Shared && shared_layer().pipewire; }

std::vector<DeviceCaps> list_inputs() { return list_alsa_inputs(); }

std::vector<std::string> system_lines() {
	// The distribution by its own name (os-release), the kernel and the processor: no host name.
	std::string distribution;
	for (const char* path : {"/etc/os-release", "/usr/lib/os-release"}) {
		std::ifstream in(path);
		for (std::string line; distribution.empty() && std::getline(in, line);)
			if (line.rfind("PRETTY_NAME=", 0) == 0) {
				distribution = line.substr(12);
				if (distribution.size() >= 2 && (distribution.front() == '"' || distribution.front() == '\'')) distribution = distribution.substr(1, distribution.size() - 2);
			}
		if (!distribution.empty()) break;
	}
	utsname u{};
	std::string kernel = uname(&u) == 0 ? std::string(u.sysname) + " " + u.release + ", " + u.machine : "Linux";
	return {"System: " + (distribution.empty() ? std::string("a Linux distribution that does not name itself") : distribution) + " (" + kernel + ")"};
}

std::string output_details(Route route, const std::string& id) {
	if (route == Route::Direct) return alsa_report(id);
	if (route == Route::Asio) return std::string(kNoAsio) + ".\n";
	if (means_default(id)) {
		const Layer layer = shared_layer();
		if (!layer.pipewire) return layer.why + ".\n" + alsa_report("default");
	}
	// The sound system first, then the card it plays to: PipeWire works through ALSA too, and
	// a driver's ways show there.
	std::string device;
	std::string out = pipewire_report(id, &device);
	if (!device.empty()) out += "\n" + alsa_report(device);
	return out;
}

std::string kernel_device_of(Route route, const std::string& id) {
	if (route == Route::Direct) return alsa_kernel_device(id);
	if (route == Route::Asio) return {};
	if (means_default(id) && !shared_layer().pipewire) return alsa_kernel_device("default");
	return pipewire_alsa_device(id == "default" ? std::string() : id);
}

std::string kernel_params_now(const std::string& device) { return alsa_params_now(device); }

}  // namespace arietta
