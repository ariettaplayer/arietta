// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Players on the listener's network: receivers, streamers, loudspeakers and television sets
// that play what they are told to fetch (UPnP's "media renderers", which DLNA is built on).
// Finding them, reading what they say about themselves, and telling them what to do.
//
// A player describes itself in a document it serves; the document names the addresses at
// which its parts take orders. Three parts matter here: the one that plays ("AVTransport":
// play this address, pause, stop, where are you), the one with the volume
// ("RenderingControl") and the one that says which kinds of audio it takes
// ("ConnectionManager").
//
// Finding players works by asking everybody on the local network at once and collecting the
// answers. A firewall on this computer commonly lets the question out and no answer in: so a
// player can also be named by its address, and the question can be sent from a port of the
// listener's choosing, which a firewall can be told to let answers in to.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace arietta {

struct UpnpPlayer {
	std::string name;                  // as its listener named it ("Living room")
	std::string model, maker;
	std::string id;                    // its own, the same every time ("uuid:...")
	std::string description;           // the address of the document it describes itself in
	std::string transport, transport_kind;       // where the part that plays takes orders, and what it calls itself
	std::string transport_orders;      // the address of the document that lists those orders
	std::string rendering, rendering_kind;       // the volume
	std::string connection, connection_kind;     // what it takes
	std::vector<std::string> takes;    // the kinds of audio it says it takes ("audio/flac"), once asked
	bool said_what_it_takes = false;   // it was asked, and answered (or has no part that could say so)
	bool usable() const { return !transport.empty(); }
	bool takes_kind(std::string_view kind) const;
};

// Reads the document at `description`. False, with the reason, if it cannot be read or
// describes nothing that plays. `takes` is asked for as well if `ask_what_it_takes`.
bool upnp_describe(const std::string& description, UpnpPlayer& player, std::string* error = nullptr, bool ask_what_it_takes = true, int timeout_ms = 4000);
// Its two halves that need no network (for tests and fuzzing): the document read, and the kinds
// of audio in a player's answer to "what do you take" ("http-get:*:audio/flac:*,...").
bool upnp_description_of(const std::string& xml, const std::string& description, UpnpPlayer& player, std::string* error = nullptr);
std::vector<std::string> upnp_kinds_in(const std::string& sink);
// Whether an answer to "who is there?" that came from `from` names a document on that very
// device. Anybody on the network can answer; one that names another place (a computer on the
// internet, the listener's router's own pages) would have this computer ask there in its name,
// so such answers are passed over.
bool upnp_names_itself(const std::string& location, const std::string& from);

// Asks everybody on the local network, from each of this computer's addresses, and describes
// those who answer as players. `from_port`: the port the question is sent from and the
// answers come to (0: any). Players found so before in this program are asked directly
// meanwhile (upnp_remembered), and are among those found where they answer that way.
std::vector<UpnpPlayer> upnp_find(int wait_ms = 2500, uint16_t from_port = 0);

// The players a search of this program has found (their descriptions, 32 at most), each asked
// for its description again, all at once: those that answer within `timeout_ms`. A firewall here
// commonly lets in only the answers to a search sent from Arietta's own port, and where that port
// is taken (an AirPlay session answers the receiver's questions about the time there), a search
// hears nothing; asking a player directly is a connection from here, which comes back. Until
// 2026-12-13 a receiver played to by AirPlay was gone from the list as a player on the network.
std::vector<UpnpPlayer> upnp_remembered(int timeout_ms);
// Remembers a player's description as a search does (tests).
void upnp_remember(const std::string& description);

// Whether the device at `address` (a number on the network) is a player, asked directly: no
// search, so its answer comes back the way the question went and a firewall here lets it in.
// The app asks every AirPlay receiver it finds this way, since many (AV receivers, HEOS) are
// network players too, which a firewall that drops the answers to a search would hide (seen
// 2026-12-18: after a new router, a firewall rule still for the old network).
// `port`: the search's own port (tests give another).
bool upnp_asked(const std::string& address, UpnpPlayer& player, int wait_ms = 1200, uint16_t port = 1900);

// Each of `addresses` (AirPlay receivers found by multicast DNS) not among `players` is asked
// directly, all at once (sixteen at most, a little over a second), and a player found so is
// added and remembered as a search's are.
void upnp_ask_also(std::vector<UpnpPlayer>& players, const std::vector<std::string>& addresses);

// The players described at these addresses, those that answer: asked all at once, no more than a few of one
// host, and not waited for longer than `timeout_ms` for all of them together.
std::vector<UpnpPlayer> upnp_describe_all(const std::vector<std::string>& descriptions, int timeout_ms);

// A player at an address the listener names: the address of its description, or its name or
// number on the network. For the latter it is asked directly, and then looked for at the
// places where players of the common makes keep their descriptions.
bool upnp_at(const std::string& where, UpnpPlayer& player, std::string* error = nullptr);

struct UpnpAnswer {
	bool ok = false;
	int status = 0;                    // of the HTTP answer; 0: the player was not reached
	int code = 0;                      // the player's own number for what went wrong (701: "not now", 714: "not this kind of file" ...)
	std::string what;                  // in words: the player's, or ours
	std::string body;
	std::string own_address;           // this computer's address as the player sees it (the one the question went out from)
	std::string value(std::string_view name) const;      // one of the values it answered with
};
// One order to one part of a player.
UpnpAnswer upnp_tell(const std::string& address, const std::string& kind, const std::string& action, const std::vector<std::pair<std::string, std::string>>& with = {},
                     int timeout_ms = 5000);

// Someone who carries out the orders of AVTransport for a player that is spoken to otherwise
// (Google Cast: cast.h) and answers in UPnP's words, so that `UpnpOutput` plays to it as to
// any player on the network. Thread-safe.
class PlayerTalk {
public:
	virtual ~PlayerTalk() = default;
	virtual UpnpAnswer tell(const std::string& action, const std::vector<std::pair<std::string, std::string>>& with, int timeout_ms) = 0;
	// Whether it takes an order that not every player has ("SetNextAVTransportURI", "Seek").
	virtual bool offers(const std::string& action) const { (void)action; return false; }
};

// "0:03:25" or "1:02:03.500" as seconds; -1 for what is no time ("NOT_IMPLEMENTED").
double upnp_seconds(const std::string& text);
// Whether the part of the player that plays offers an order ("SetNextAVTransportURI"), as the list it gives of
// its orders has it; nothing where it gives none, or does not answer.
std::optional<bool> upnp_offers(const UpnpPlayer& player, const std::string& action, int timeout_ms = 2500);
// The description of one piece of audio that goes along with its address when a player is told
// to play it ("DIDL-Lite"): what it is called and what kind of audio it is.
// With `audio` it says all there is to say about it, as many players that ask for it have it said.
struct UpnpAudio {
	uint32_t rate = 0;
	unsigned bits = 0, channels = 0;
	std::string dlna;                  // the fourth part of its protocolInfo ("DLNA.ORG_OP=00;..."); empty: "*"
	uint64_t bytes = 0;                // its size, if it has one
	std::string duration;              // ... and how long it plays then: "0:03:12.500"
};
// ... and the music in it, for a player that shows it.
struct UpnpSong {
	std::string artist, album;
	std::string picture;               // the address of a picture (JPEG)
	bool live = false;                 // a station
};
std::string upnp_item(const std::string& address, const std::string& kind, const std::string& title, const UpnpAudio* audio = nullptr, const UpnpSong* song = nullptr);

}  // namespace arietta
