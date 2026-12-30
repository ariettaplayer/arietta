// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/alsa_reserve.h"

#if ARIETTA_HAVE_SDBUS

#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include <systemd/sd-bus.h>

namespace arietta {

namespace {

constexpr const char* kInterface = "org.freedesktop.ReserveDevice1";

struct Held final : DeviceReservation {
	sd_bus* bus = nullptr;
	sd_bus_slot* slot = nullptr;
	std::string name, path, application, device;
	std::atomic<bool> quit{false};
	std::thread service;

	~Held() override {
		quit = true;
		if (service.joinable()) service.join();
		if (bus) {
			sd_bus_release_name(bus, name.c_str());
			sd_bus_flush(bus);
			if (slot) sd_bus_slot_unref(slot);
			sd_bus_close(bus);
			sd_bus_unref(bus);
		}
	}
};

// We play to the device and nobody else can meanwhile: asked to let go, we say no.
int on_request_release(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "b", 0); }

int get_priority(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
	return sd_bus_message_append(reply, "i", (int32_t)0);
}
int get_application(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void* data, sd_bus_error*) {
	return sd_bus_message_append(reply, "s", static_cast<Held*>(data)->application.c_str());
}
int get_device(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void* data, sd_bus_error*) {
	return sd_bus_message_append(reply, "s", static_cast<Held*>(data)->device.c_str());
}

const sd_bus_vtable kVtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("RequestRelease", "i", "b", on_request_release, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("Priority", "i", get_priority, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("ApplicationName", "s", get_application, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("ApplicationDeviceName", "s", get_device, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END,
};

// The holder's own name for itself, for telling the listener who it is.
std::string holder_name(sd_bus* bus, const std::string& name, const std::string& path) {
	sd_bus_error error = SD_BUS_ERROR_NULL;
	char* text = nullptr;
	std::string out;
	if (sd_bus_get_property_string(bus, name.c_str(), path.c_str(), kInterface, "ApplicationName", &error, &text) >= 0 && text) out = text;
	std::free(text);
	sd_bus_error_free(&error);
	return out.empty() ? "another program" : out;
}

}  // namespace

std::unique_ptr<DeviceReservation> DeviceReservation::acquire(int card, const std::string& application, const std::string& device, Result* result,
                                                              std::string* detail) {
	const auto say = [&](Result r, const std::string& text) {
		if (result) *result = r;
		if (detail) *detail = text;
	};
	auto held = std::make_unique<Held>();
	held->name = "org.freedesktop.ReserveDevice1.Audio" + std::to_string(card);
	held->path = "/org/freedesktop/ReserveDevice1/Audio" + std::to_string(card);
	held->application = application;
	held->device = device;
	if (sd_bus_open_user(&held->bus) < 0) {
		held->bus = nullptr;
		say(Result::NoBus, "there is no session bus");
		return nullptr;
	}
	sd_bus* bus = held->bus;
	if (sd_bus_add_object_vtable(bus, &held->slot, held->path.c_str(), kInterface, kVtable, held.get()) < 0) {
		say(Result::NoBus, "the session bus did not take our object");
		return nullptr;
	}
	// Free? Then it is ours. (Others may replace us only by asking first: no ALLOW_REPLACEMENT.)
	int r = sd_bus_request_name(bus, held->name.c_str(), 0);
	if (r < 0) {
		// Held by someone: ask them to let go. A sound system closes the device before it answers.
		const std::string holder = holder_name(bus, held->name, held->path);
		sd_bus_error error = SD_BUS_ERROR_NULL;
		sd_bus_message* reply = nullptr;
		int agreed = 0;
		const int called = sd_bus_call_method(bus, held->name.c_str(), held->path.c_str(), kInterface, "RequestRelease", &error, &reply, "i", (int32_t)INT_MAX);
		if (called >= 0) sd_bus_message_read(reply, "b", &agreed);
		sd_bus_message_unref(reply);
		sd_bus_error_free(&error);
		if (called >= 0 && !agreed) {
			say(Result::Refused, holder + " holds the device and will not let go of it");
			return nullptr;
		}
		// It agreed (or does not answer such questions: then its name tells whether it can be replaced).
		r = sd_bus_request_name(bus, held->name.c_str(), SD_BUS_NAME_REPLACE_EXISTING);
		if (r < 0) {
			say(Result::Refused, holder + " holds the device and did not give it up");
			return nullptr;
		}
	}
	// From here on a thread answers whoever asks about the card, for as long as we hold it.
	Held* h = held.get();
	held->service = std::thread([h] {
		while (!h->quit.load()) {
			const int did = sd_bus_process(h->bus, nullptr);
			if (did < 0) break;
			if (did == 0) sd_bus_wait(h->bus, 100'000);
		}
	});
	say(Result::Held, "");
	return held;
}

}  // namespace arietta

#else

namespace arietta {

std::unique_ptr<DeviceReservation> DeviceReservation::acquire(int, const std::string&, const std::string&, Result* result, std::string* detail) {
	if (result) *result = Result::NoBus;
	if (detail) *detail = "built without support for asking the sound system";
	return nullptr;
}

}  // namespace arietta

#endif

namespace arietta {

void CardClaim::ask(int card, const std::string& application, const std::string& device, int64_t now_ms) {
	if (held_ || nobody_ || card < 0 || (asked_ && now_ms - answered_ms_ < 1000)) return;
	refusal_.clear();
	DeviceReservation::Result result = DeviceReservation::Result::NoBus;
	std::string detail;
	const auto began = std::chrono::steady_clock::now();
	held_ = DeviceReservation::acquire(card, application, device, &result, &detail);
	asked_ = true;
	answered_ms_ = now_ms + std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
	nobody_ = result == DeviceReservation::Result::NoBus;
	if (result == DeviceReservation::Result::Refused) refusal_ = detail;
}

}  // namespace arietta
