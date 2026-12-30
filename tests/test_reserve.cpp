// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Asking for a sound card on the session bus, against a stand-in for a sound system that holds a
// card nobody has (number 987), so that nothing real is touched. Skipped where there is no session
// bus or no sd-bus.
#include <gtest/gtest.h>

#include "engine/alsa_reserve.h"

#if ARIETTA_HAVE_SDBUS

#include <atomic>
#include <chrono>
#include <climits>
#include <thread>

#include <systemd/sd-bus.h>

using namespace arietta;

namespace {

constexpr int kCard = 987;
const char* const kName = "org.freedesktop.ReserveDevice1.Audio987";
const char* const kPath = "/org/freedesktop/ReserveDevice1/Audio987";
const char* const kInterface = "org.freedesktop.ReserveDevice1";

// What a sound system does: holds the name, lets itself be replaced, and answers a request to let go.
struct Holder {
	bool agrees = true;
	std::atomic<bool> ready{false}, asked{false}, lost{false}, quit{false};
	std::atomic<int> asked_priority{0};
	std::thread thread;

	static int on_request(sd_bus_message* m, void* data, sd_bus_error*) {
		auto* h = static_cast<Holder*>(data);
		int32_t priority = 0;
		sd_bus_message_read(m, "i", &priority);
		h->asked_priority = priority;
		h->asked = true;
		return sd_bus_reply_method_return(m, "b", h->agrees ? 1 : 0);
	}
	static int get_name(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
		return sd_bus_message_append(reply, "s", "Test sound system");
	}
	static int on_lost(sd_bus_message* m, void* data, sd_bus_error*) {
		const char* name = nullptr;
		if (sd_bus_message_read(m, "s", &name) >= 0 && name && std::string(name) == kName) static_cast<Holder*>(data)->lost = true;
		return 0;
	}

	bool start() {
		static const sd_bus_vtable vtable[] = {
			SD_BUS_VTABLE_START(0),
			SD_BUS_METHOD("RequestRelease", "i", "b", on_request, SD_BUS_VTABLE_UNPRIVILEGED),
			SD_BUS_PROPERTY("ApplicationName", "s", get_name, 0, SD_BUS_VTABLE_PROPERTY_CONST),
			SD_BUS_VTABLE_END,
		};
		std::atomic<int> state{0};
		thread = std::thread([this, &state] {
			sd_bus* bus = nullptr;
			if (sd_bus_open_user(&bus) < 0 || sd_bus_add_object_vtable(bus, nullptr, kPath, kInterface, vtable, this) < 0 ||
			    sd_bus_match_signal(bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameLost", on_lost, this) < 0 ||
			    sd_bus_request_name(bus, kName, SD_BUS_NAME_ALLOW_REPLACEMENT) < 0) {
				state = -1;
				if (bus) sd_bus_unref(bus);
				return;
			}
			state = 1;
			ready = true;
			while (!quit) {
				if (sd_bus_process(bus, nullptr) == 0) sd_bus_wait(bus, 20'000);
			}
			sd_bus_release_name(bus, kName);
			sd_bus_flush(bus);
			sd_bus_close(bus);
			sd_bus_unref(bus);
		});
		for (int i = 0; i < 2000 && state == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return state == 1;
	}
	~Holder() {
		quit = true;
		if (thread.joinable()) thread.join();
	}
};

bool has_owner() {
	sd_bus* bus = nullptr;
	if (sd_bus_open_user(&bus) < 0) return false;
	sd_bus_message* reply = nullptr;
	int owned = 0;
	if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", nullptr, &reply, "s", kName) >= 0)
		sd_bus_message_read(reply, "b", &owned);
	sd_bus_message_unref(reply);
	sd_bus_close(bus);
	sd_bus_unref(bus);
	return owned != 0;
}

bool wait_for(const std::atomic<bool>& flag) {
	for (int i = 0; i < 2000 && !flag; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return flag;
}

}  // namespace

TEST(Reservation, AFreeCardIsTakenAndGivenBack) {
	DeviceReservation::Result result;
	std::string detail;
	auto held = DeviceReservation::acquire(kCard, "Arietta test", "hw:987", &result, &detail);
	if (result == DeviceReservation::Result::NoBus) GTEST_SKIP() << detail;
	ASSERT_EQ(result, DeviceReservation::Result::Held) << detail;
	ASSERT_NE(held, nullptr);
	EXPECT_TRUE(has_owner());
	held.reset();
	EXPECT_FALSE(has_owner());
}

TEST(Reservation, AHolderThatAgreesLetsGo) {
	Holder system;
	if (!system.start()) GTEST_SKIP() << "no session bus";
	DeviceReservation::Result result;
	std::string detail;
	auto held = DeviceReservation::acquire(kCard, "Arietta test", "hw:987", &result, &detail);
	ASSERT_EQ(result, DeviceReservation::Result::Held) << detail;
	EXPECT_TRUE(system.asked.load());
	EXPECT_EQ(system.asked_priority.load(), INT_MAX);
	EXPECT_TRUE(wait_for(system.lost));               // the holder is told that the name is no longer its
	// While we hold the card, we do not let go of it either: a second request is refused, by name.
	auto second = DeviceReservation::acquire(kCard, "Someone else", "hw:987", &result, &detail);
	EXPECT_EQ(result, DeviceReservation::Result::Refused);
	EXPECT_EQ(second, nullptr);
	EXPECT_NE(detail.find("Arietta test holds the device and will not let go"), std::string::npos) << detail;
	held.reset();
	EXPECT_FALSE(has_owner());                        // free again, for the sound system to take back
}

TEST(Reservation, AHolderThatRefusesIsNamed) {
	Holder system;
	system.agrees = false;
	if (!system.start()) GTEST_SKIP() << "no session bus";
	DeviceReservation::Result result;
	std::string detail;
	auto held = DeviceReservation::acquire(kCard, "Arietta test", "hw:987", &result, &detail);
	EXPECT_EQ(result, DeviceReservation::Result::Refused);
	EXPECT_EQ(held, nullptr);
	EXPECT_NE(detail.find("Test sound system holds the device and will not let go"), std::string::npos) << detail;
	EXPECT_TRUE(has_owner());                         // it still has it
	EXPECT_FALSE(system.lost.load());
}

// Refused once, the card is asked for again when it is next wanted, though not at once: whoever refused may be gone.
TEST(Reservation, ACardRefusedIsAskedForAgain) {
	auto stubborn = std::make_unique<Holder>();
	stubborn->agrees = false;
	if (!stubborn->start()) GTEST_SKIP() << "no session bus";
	CardClaim claim;
	claim.ask(-1, "Arietta test", "hw:987", 0);          // a card that is not there yet: that is no answer
	EXPECT_FALSE(stubborn->asked.load());
	claim.ask(kCard, "Arietta test", "hw:987", 100);
	EXPECT_TRUE(stubborn->asked.load());
	EXPECT_FALSE(claim.held());
	EXPECT_NE(claim.refusal().find("Test sound system holds the device"), std::string::npos) << claim.refusal();
	stubborn->asked = false;
	claim.ask(kCard, "Arietta test", "hw:987", 200);     // the same opening asks once more
	EXPECT_FALSE(stubborn->asked.load());
	stubborn.reset();
	Holder agrees;
	ASSERT_TRUE(agrees.start());
	claim.ask(kCard, "Arietta test", "hw:987", 60000);
	EXPECT_TRUE(agrees.asked.load());
	EXPECT_TRUE(claim.held());
	EXPECT_EQ(claim.refusal(), "");
}

#else

TEST(Reservation, NotBuiltIn) {
	arietta::DeviceReservation::Result result;
	EXPECT_EQ(arietta::DeviceReservation::acquire(0, "x", "hw:0", &result, nullptr), nullptr);
	EXPECT_EQ(result, arietta::DeviceReservation::Result::NoBus);
}

#endif
