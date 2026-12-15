// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Google Cast: Chromecasts, and loudspeakers, televisions and receivers with Cast built in.
//
// Such a device is told what to play much as a UPnP player is (upnp_output.h): it is given an
// address of this computer, fetches the stream from there, and plays it. So it is played to by
// `UpnpOutput` itself, with everything that output has learnt about players on the network
// (the pace, the place worked out and not believed, one order at a time, plainer by steps);
// what differs is only how orders are given and answered, which `CastTalk` does: it takes the
// orders of UPnP's AVTransport (SetAVTransportURI, Play, Pause, Stop, GetTransportInfo,
// GetPositionInfo) and carries them out the Cast way, answering in UPnP's words.
//
// The Cast way (the "CASTV2" protocol, as the open-source senders document it): an encrypted
// connection (tls_stream.h) to the device's port (8009 for most; a group of loudspeakers has
// another), on which messages go both ways, each a length of four bytes and a protocol buffer
// (`CastMessage`: source, destination, namespace, JSON text). A connection to the device
// ("receiver-0"), a ping every five seconds both ways, the Default Media Receiver started
// (the app every Cast device has, CC1AD845), a connection to it, and its media orders: LOAD
// (the address, the kind of audio, the title), PLAY, PAUSE, STOP, GET_STATUS, answered with
// MEDIA_STATUS (IDLE, BUFFERING, PLAYING, PAUSED; the time in seconds).
//
// **Arietta never sets a Cast device's volume** (no SET_VOLUME), as it never sets a UPnP
// player's: full volume here must not mean full volume on a loudspeaker.
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engine/json_lite.h"
#include "engine/upnp.h"
#include "engine/upnp_output.h"

namespace arietta {

struct MdnsService;

class CastLink;

// One message of the Cast protocol.
struct CastMessage {
	std::string source, destination, space;        // `space`: the namespace ("urn:x-cast:com.google.cast.media")
	std::string text;                              // the payload: JSON
	bool binary = false;                           // a binary payload (none of the namespaces used here has one)
};
// As it goes over the wire: the length (four bytes, the highest first), then the protocol buffer.
std::string cast_frame(const CastMessage& m);
// The protocol buffer alone, read; false for anything that is not one (bounded, as it is the
// device's). Fields not known are passed over.
bool read_cast_message(std::string_view bytes, CastMessage& out);
constexpr size_t kLargestCastMessage = 1u << 20;
// Notes that the device closed a connection of that name (a CLOSE it sent). The device chooses the
// names and how many CLOSEs it sends, so the list stays short: a name once, the newest 64.
void note_closed(std::vector<std::string>& closed, const std::string& name);

// A Cast device as it is known: where, and what it calls itself.
struct CastDevice {
	std::string address;
	uint16_t port = 8009;
	std::string name, model, id;
	// "192.168.1.30:8009", the id an output is kept under.
	std::string where() const;
};
// "192.168.1.30:8009" or "192.168.1.30" in its parts; false for anything else.
bool parse_cast_where(const std::string& where, CastDevice& out);

// Those that answer on the local network within `wait_ms` (multicast DNS, "_googlecast._tcp").
std::vector<CastDevice> cast_find(int wait_ms, uint16_t from_port = 0);
// What a multicast DNS answer of the kind "_googlecast._tcp" says of a device.
CastDevice cast_device_of(const MdnsService& service);
// The device at an address the listener typed ("192.168.1.30", or with ":port"): asked by
// multicast DNS directly, else by a connection to its port; false, with the reason, if neither.
bool cast_at(const std::string& where, CastDevice& device, std::string* error = nullptr);

// The orders of AVTransport, carried out on a Cast device. Made once per output; it connects
// when first asked, and again whenever the connection was lost. Thread-safe.
class CastTalk : public PlayerTalk {
public:
	struct Options {
		std::string address;
		uint16_t port = 8009;
		std::string app = "CC1AD845";              // the Default Media Receiver
		int ping_ms = 5000;
		int silent_ms = 15000;                     // nothing at all from the device for so long: the connection is lost
	};
	explicit CastTalk(Options options);
	~CastTalk() override;
	UpnpAnswer tell(const std::string& action, const std::vector<std::pair<std::string, std::string>>& with, int timeout_ms) override;

private:
	struct Status;
	bool connected(int timeout_ms, std::string* error);
	bool app_up(int timeout_ms, std::string* error);
	bool media_status(int timeout_ms, std::string* error);
	void take(const Json& answer);
	Options options_;
	std::unique_ptr<CastLink> link_;
	std::unique_ptr<Status> status_;
};

// What a Cast device is, for `UpnpOutput::Options`: its name, the kinds of audio it takes, and
// the transport that says "this player is spoken to otherwise".
UpnpPlayer cast_player(const CastDevice& device);
// How a Cast device is played to: `UpnpOutput` with a `CastTalk`, at most 96 kHz and 24 bits
// (what Google says its devices play), never bare samples (they take none), DSD as PCM.
UpnpOutput::Options cast_output_options(const CastDevice& device);

}  // namespace arietta
