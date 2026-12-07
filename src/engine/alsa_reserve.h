// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Asking for a sound card, the way programs on a Linux desktop do it among themselves.
//
// A sound system (PipeWire's session manager, PulseAudio, JACK) keeps the cards it looks after
// reserved under a name on the session bus: org.freedesktop.ReserveDevice1.Audio<card number>.
// Whoever wants a card for itself asks the holder to let go (RequestRelease); a holder that agrees
// closes the device and gives the name up, and takes both back when the name is free again. So a
// player that wants a DAC to itself does not have to wait for the sound system to grow tired of it,
// and the sound system knows the card is taken instead of running into a busy device.
//
// Without a session bus, or built without sd-bus, there is nobody to ask: acquire() says so and
// opening the device decides.
#include <memory>
#include <string>

namespace arietta {

class DeviceReservation {
public:
	enum class Result {
		Held,      // the card is ours until this object goes
		NoBus,     // no session bus (or no support built in): nothing was asked
		Refused,   // the holder will not let go; `detail` names it
	};
	// card: the ALSA card number. application: our name, for whoever asks who holds the card.
	static std::unique_ptr<DeviceReservation> acquire(int card, const std::string& application, const std::string& device, Result* result,
	                                                  std::string* detail);
	virtual ~DeviceReservation() = default;   // gives the card back
};

}  // namespace arietta
