// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Music on a server of the listener's own (one that speaks the Subsonic API: Navidrome, Gonic,
// Airsonic, Ampache and others). A track there is a TrackRef whose path is "server:<key>/<id>":
// the key the app gave the server, and the server's own id of the song. The queue, the state
// file and the record of what was listened to keep only that; the server's address and what
// lets Arietta in (the listener's name and a token made from their password) stay with whoever
// knows the servers (the app's `Servers`), which hands out an address to fetch the song from at
// the moment it is opened (`set_server_addresses`).
//
// The song is fetched as the file it is on the server ("format=raw": nothing transcoded) and
// played like a file on a web server (radio.h): read ahead on a thread of its own, so the
// player loop never waits for the network; jumps where the server takes ranges; a connection
// that breaks off goes on where it was.
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "engine/source.h"

namespace arietta {

bool is_server_path(std::string_view path);
std::string server_path(std::string_view key, std::string_view item);
// The key and the item of a server's path; false if it is none.
bool split_server_path(std::string_view path, std::string& key, std::string& item);

// Given a server's key and a song's id, the address to fetch it from (http or https), or "" if
// that server is not known (any more). Called on the player's thread: it must not wait for the
// window's.
using ServerAddresses = std::function<std::string(const std::string& key, const std::string& item)>;
void set_server_addresses(ServerAddresses addresses);

// The track as a source. Throws SourceError with a reason that never holds the address (it
// carries what lets Arietta in).
std::unique_ptr<Source> open_server_track(const std::string& path);

}  // namespace arietta
