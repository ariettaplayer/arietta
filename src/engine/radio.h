// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Internet radio. A station is an address on the network (http or https) whose music goes on for
// as long as one listens: Icecast and SHOUTcast servers, a station's HLS playlist, a file on a
// web server. The address is the queue entry's path (TrackRef::path), so a station goes into the
// queue, the state file and the record of what was listened to like any track.
//
// How a station plays (StationSource in radio.cpp):
// - A thread of its own reads and decodes the station ahead (StationTimes::ahead), so that the
//   player loop never waits for the network. A station that is slow to send gives "nothing yet"
//   (Source::waiting): the output then plays silence without moving on, and the listener's keys
//   keep working.
// - Nothing is handed out until there is a cushion of audio (StationTimes::cushion), at the
//   start and again after the station ran dry for a second: one short wait sounds better than
//   many short gaps.
// - A connection that breaks is made again, for up to StationTimes::back; what comes after is
//   the station as it is then (what it sent meanwhile is gone). A station that comes back with
//   another kind of audio ends this source, since a source cannot change its format, and says
//   so (Source::again): the player opens the entry anew, in a stream of the new format.
// - What it says it plays (its "StreamTitle", sent within the stream) becomes the entry's title
//   and artist when that moment is heard (Source::retitled); its own name ("icy-name") is the
//   album.
// - It cannot be jumped in: a seek does nothing.
// - A file on a web server (it says how long it is) ends where it ends.
//
// Only http and https are followed, also where a station's answer leads; certificates are
// checked; Arietta names itself "Arietta/<version>" and sends nothing else about anybody.
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engine/source.h"

namespace arietta {

// "http://..." or "https://...", in any case.
bool is_stream_url(std::string_view path);

// What a station says it plays now: "StreamTitle='Some Band - A Song';StreamUrl='';" is artist
// "Some Band" and title "A Song"; a title without " - " is all title. Empty if it says nothing.
struct StationSays {
	std::string artist, title;
	bool empty() const { return artist.empty() && title.empty(); }
};
StationSays parse_stream_title(std::string_view packet);
// The value of one of a station's "icy-" lines ("icy-name: Some Radio\n..."), whatever its case.
std::string icy_value(std::string_view headers, std::string_view name);

struct StationTimes {
	double answer = 15;        // seconds for the first audio to come
	double back = 30;          // for a station that was lost to come back
	double cushion = 1.5;      // of audio before anything is handed out
	double ahead = 30;         // decoded ahead at most (during a pause: what is heard after it)
	double dry = 1.0;          // nothing for this long: a cushion again before anything is handed out
};
void set_station_times(const StationTimes& times);   // tests
StationTimes station_times();

// A station's source. Throws SourceError with the reason if no audio came in time.
std::unique_ptr<Source> open_station(const std::string& url);

// Station files: the ".pls" kind SHOUTcast and station directories hand out ("File1=http://...",
// "Title1=..."). The addresses with their titles, in the order of their numbers; what is no
// http or https address is passed over.
struct StationEntry {
	std::string url, title;
};
bool is_pls_file(std::string_view name);
std::vector<StationEntry> parse_pls(std::string_view text);
bool read_pls(const std::string& path, std::vector<StationEntry>& out, std::string* error = nullptr);

// A name for a station that has not said its own: the address's host ("radio.example.org").
std::string station_name_of(std::string_view url);

}  // namespace arietta
