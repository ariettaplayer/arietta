// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/upnp.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "engine/http_lite.h"
#include "engine/net.h"
#include "engine/wire.h"
#include "engine/xml_lite.h"

namespace arietta {

namespace {

const char* const kEverybody = "239.255.255.250";      // the address at which every device listens for "who is there?"
constexpr uint16_t kEverybodyPort = 1900;

std::string lower(std::string s) {
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

void say(std::string* error, const std::string& what) {
	if (error) *error = what;
}

// The line "name: value" of an answer to "who is there?".
std::string line_of(const std::string& packet, const std::string& name) {
	const std::string low = lower(packet);
	size_t at = low.find("\r\n" + name + ":");
	if (at == std::string::npos) return {};
	at += 2 + name.size() + 1;
	const size_t end = packet.find("\r\n", at);
	std::string value = packet.substr(at, end == std::string::npos ? std::string::npos : end - at);
	while (!value.empty() && value.front() == ' ') value.erase(value.begin());
	while (!value.empty() && (value.back() == ' ' || value.back() == '\r')) value.pop_back();
	return value;
}

std::string question(const std::string& whom) {
	return "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " + whom + "\r\n\r\n";
}

const char* const kPlayerKind = "urn:schemas-upnp-org:device:MediaRenderer:1";

constexpr size_t kLargestDescription = 1 << 20;   // a real one is some kilobytes; the largest seen, a receiver's with its icons listed, under 100 KB
constexpr size_t kMostKinds = 1024;               // kinds of audio one player says it takes (real ones: some dozens)
constexpr size_t kMostAnswers = 32;               // devices that answer "who is there?" whose descriptions are read

}  // namespace

bool upnp_names_itself(const std::string& location, const std::string& from) {
	const Url url = parse_url(location);
	return url.ok && !from.empty() && url.host == from;
}

bool UpnpPlayer::takes_kind(std::string_view kind) const {
	return std::any_of(takes.begin(), takes.end(), [&](const std::string& t) { return t == kind; });
}

bool upnp_describe(const std::string& description, UpnpPlayer& player, std::string* error, bool ask_what_it_takes, int timeout_ms) {
	player = UpnpPlayer{};
	HttpAnswer answer;
	std::string why;
	if (!http_ask("GET", description, {}, {}, answer, timeout_ms, &why)) {
		say(error, why);
		return false;
	}
	if (answer.status != 200) {
		say(error, "no description of a player is at that address (the device said " + std::to_string(answer.status) + ")");
		return false;
	}
	if (answer.body.size() > kLargestDescription) {
		say(error, "the device at that address describes itself at a length no player does");
		return false;
	}
	if (!upnp_description_of(answer.body, description, player, error)) return false;
	if (ask_what_it_takes) player.said_what_it_takes = player.connection.empty();
	if (ask_what_it_takes && !player.connection.empty()) {
		const UpnpAnswer said = upnp_tell(player.connection, player.connection_kind, "GetProtocolInfo", {}, timeout_ms);
		player.said_what_it_takes = said.ok || said.status != 0;
		player.takes = upnp_kinds_in(said.value("Sink"));
	}
	return true;
}

bool upnp_description_of(const std::string& xml, const std::string& description, UpnpPlayer& player, std::string* error) {
	player = UpnpPlayer{};
	// A device may hold devices; the one that plays is the one that says so. Its parts are
	// looked for in it, so that the "what it takes" of a part that serves music is not taken
	// for the one of the part that plays it.
	std::string playing;
	for (const std::string& device : xml_elements(xml, "device")) {
		if (xml_value(device, "deviceType").find("MediaRenderer") == std::string::npos) continue;
		// The innermost that says so: one that holds another that says so too is the outer one.
		if (playing.empty() || device.size() < playing.size()) playing = device;
	}
	if (playing.empty()) {
		say(error, "the device at that address is no player (it has no part that plays what it is told to)");
		return false;
	}
	player.description = description;
	// What its listener calls it stands with the device as a whole, as a rule.
	player.name = xml_value(xml, "friendlyName");
	if (player.name.empty()) player.name = xml_value(playing, "friendlyName");
	player.model = xml_value(xml, "modelName");
	player.maker = xml_value(xml, "manufacturer");
	player.id = xml_value(playing, "UDN");
	// Addresses in the document are to be read from where the document says, or from where it came:
	// but only at the device's own host. A description is anybody's to write, and one that names
	// another host (127.0.0.1, the router) would have this computer send orders of its shape there.
	const auto host_of = [](const std::string& address) {
		const Url url = parse_url(address);
		std::string host = url.ok ? url.host : std::string();
		for (char& c : host) c = (char)std::tolower((unsigned char)c);
		return host;
	};
	const std::string own_host = host_of(description);
	const auto own = [&](const std::string& address) { return !own_host.empty() && host_of(address) == own_host; };
	std::string base = xml_value(xml, "URLBase");
	if (base.empty() || !own(base)) base = description;
	// A kind goes into a header of every order: a URN and nothing else.
	const auto a_kind = [](const std::string& kind) {
		return kind.starts_with("urn:") && kind.size() <= 256 && kind.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:._-") == std::string::npos;
	};
	for (const std::string& service : xml_elements(playing, "service")) {
		const std::string kind = xml_value(service, "serviceType");
		const std::string address = join_url(base, xml_value(service, "controlURL"));
		if (address.empty() || !own(address) || !a_kind(kind)) continue;
		if (kind.find("AVTransport") != std::string::npos) {
			player.transport = address;
			player.transport_kind = kind;
			const std::string orders = join_url(base, xml_value(service, "SCPDURL"));
			player.transport_orders = own(orders) ? orders : std::string();
		} else if (kind.find("RenderingControl") != std::string::npos) {
			player.rendering = address;
			player.rendering_kind = kind;
		} else if (kind.find("ConnectionManager") != std::string::npos) {
			player.connection = address;
			player.connection_kind = kind;
		}
	}
	if (!player.usable()) {
		say(error, "the player at that address does not say where it takes orders");
		return false;
	}
	return true;
}

std::vector<std::string> upnp_kinds_in(const std::string& sink) {
	// "http-get:*:audio/flac:*,http-get:*:audio/wav:DLNA.ORG_PN=...": the third part of each.
	std::set<std::string> kinds;
	size_t at = 0;
	while (at < sink.size() && kinds.size() < kMostKinds) {
		size_t end = sink.find(',', at);
		if (end == std::string::npos) end = sink.size();
		const std::string one = sink.substr(at, end - at);
		at = end + 1;
		const size_t a = one.find(':'), b = a == std::string::npos ? a : one.find(':', a + 1), c = b == std::string::npos ? b : one.find(':', b + 1);
		if (c == std::string::npos || one.compare(0, 8, "http-get") != 0) continue;
		const std::string kind = lower(one.substr(b + 1, c - b - 1));
		if (kind.compare(0, 6, "audio/") == 0) kinds.insert(kind);
	}
	return {kinds.begin(), kinds.end()};
}

namespace {
// Does `one` for 0 to n - 1 at once, each in a thread of its own, and has them give up what they wait
// for on the network after `most_ms`, or once whoever waits here has been asked to (net::GiveUp).
void all_at_once(size_t n, int most_ms, const std::function<void(size_t)>& one) {
	std::atomic<bool> enough{false};
	std::mutex mutex;
	std::condition_variable over;
	size_t left = n;
	std::vector<std::thread> threads;
	for (size_t i = 0; i < n; ++i)
		threads.emplace_back([&, i] {
			{
				const net::GiveUp until(enough);
				one(i);
			}
			std::lock_guard lock(mutex);
			--left;
			over.notify_all();
		});
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(most_ms);
	{
		std::unique_lock lock(mutex);
		while (left > 0 && !net::given_up() && std::chrono::steady_clock::now() < until) over.wait_for(lock, std::chrono::milliseconds(50));
	}
	enough = true;
	for (std::thread& t : threads) t.join();
}
constexpr size_t kMostOfOneHost = 4;              // descriptions of one device that are read (a receiver has two or three)

std::mutex g_remembered_mutex;
std::vector<std::string> g_remembered;           // descriptions of players a search found, newest last
}  // namespace

void upnp_remember(const std::string& description) {
	if (description.empty()) return;
	std::lock_guard lock(g_remembered_mutex);
	g_remembered.erase(std::remove(g_remembered.begin(), g_remembered.end(), description), g_remembered.end());
	g_remembered.push_back(description);
	if (g_remembered.size() > kMostAnswers) g_remembered.erase(g_remembered.begin());
}

std::vector<UpnpPlayer> upnp_describe_all(const std::vector<std::string>& descriptions, int timeout_ms) {
	std::vector<std::string> ask;
	std::map<std::string, size_t> of_host;
	for (const std::string& description : descriptions)
		if (++of_host[lower(parse_url(description).host)] <= kMostOfOneHost) ask.push_back(description);
	std::vector<UpnpPlayer> said(ask.size());
	std::vector<char> ok(ask.size(), 0);
	all_at_once(ask.size(), timeout_ms, [&](size_t i) { ok[i] = upnp_describe(ask[i], said[i], nullptr, true, timeout_ms) && said[i].usable(); });
	std::vector<UpnpPlayer> out;
	for (size_t i = 0; i < ask.size(); ++i)
		if (ok[i]) out.push_back(std::move(said[i]));
	return out;
}

std::vector<UpnpPlayer> upnp_remembered(int timeout_ms) {
	std::vector<std::string> known;
	{
		std::lock_guard lock(g_remembered_mutex);
		known = g_remembered;
	}
	std::vector<UpnpPlayer> out;
	for (UpnpPlayer& player : upnp_describe_all(known, timeout_ms))
		if (std::none_of(out.begin(), out.end(), [&](const UpnpPlayer& p) { return p.id == player.id && !p.id.empty(); })) out.push_back(std::move(player));
	return out;
}

std::vector<UpnpPlayer> upnp_find(int wait_ms, uint16_t from_port) {
	std::vector<UpnpPlayer> out;
	net::Packets packets;
	if (!packets.open(from_port) && !packets.open(0)) return out;
	// Those found before, asked directly while the search waits for answers.
	std::vector<UpnpPlayer> before;
	std::thread directly([&before, wait_ms] { before = upnp_remembered(std::min(wait_ms, 2500)); });
	struct Join {
		std::thread& t;
		~Join() { if (t.joinable()) t.join(); }
	} join{directly};
	// From every network this computer is on; twice, since such packets get lost.
	const std::vector<std::string> mine = net::own_addresses();
	for (int round = 0; round < 2; ++round) {
		for (const std::string& address : mine) packets.send(kEverybody, kEverybodyPort, question(kPlayerKind), address);
		if (mine.empty()) packets.send(kEverybody, kEverybodyPort, question(kPlayerKind));
	}
	std::vector<std::string> seen;
	std::map<std::string, size_t> of_one;       // one device that names a new address each time leaves room for the others
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
	for (;;) {
		const int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		if (left <= 0) break;
		std::string packet, from;
		if (!packets.receive(packet, from, left)) break;
		const std::string where = line_of(packet, "location");
		if (where.empty() || !upnp_names_itself(where, from) || std::find(seen.begin(), seen.end(), where) != seen.end() || ++of_one[from] > kMostOfOneHost) continue;
		seen.push_back(where);
		if (seen.size() >= kMostAnswers) break;
	}
	packets.close();                               // (the port is AirPlay's for its clock: not held while slow devices are read)
	directly.join();
	const auto have = [&out](const UpnpPlayer& player) {
		return std::any_of(out.begin(), out.end(), [&](const UpnpPlayer& p) { return (p.id == player.id && !p.id.empty()) || p.description == player.description; });
	};
	for (UpnpPlayer& player : before)
		if (!have(player)) out.push_back(std::move(player));
	std::erase_if(seen, [&](const std::string& where) { return std::any_of(out.begin(), out.end(), [&](const UpnpPlayer& p) { return p.description == where; }); });
	for (UpnpPlayer& player : upnp_describe_all(seen, 4000))
		if (!have(player)) out.push_back(std::move(player));
	for (const UpnpPlayer& player : out) upnp_remember(player.description);
	std::sort(out.begin(), out.end(), [](const UpnpPlayer& a, const UpnpPlayer& b) { return a.name < b.name; });
	return out;
}

bool upnp_asked(const std::string& address, UpnpPlayer& player, int wait_ms, uint16_t port) {
	// The answer to a question put to one device comes back the way the question went, which a
	// firewall that keeps track of connections lets in.
	net::Packets packets;
	if (!packets.open(0)) return false;
	packets.send(address, port, question(kPlayerKind));
	packets.send(address, port, question("ssdp:all"));
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
	for (;;) {
		const int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		std::string packet, from;
		if (left <= 0 || !packets.receive(packet, from, left)) return false;
		const std::string at = line_of(packet, "location");
		if (!at.empty() && upnp_names_itself(at, from) && upnp_describe(at, player, nullptr)) return true;
	}
}

void upnp_ask_also(std::vector<UpnpPlayer>& players, const std::vector<std::string>& addresses) {
	const auto listed = [&](const std::string& address) {
		return std::any_of(players.begin(), players.end(), [&](const UpnpPlayer& p) {
			return p.description.find("//" + address + ":") != std::string::npos || p.description.find("//" + address + "/") != std::string::npos;
		});
	};
	std::vector<std::string> ask;
	for (const std::string& a : addresses)
		if (!a.empty() && ask.size() < 16 && !listed(a) && std::find(ask.begin(), ask.end(), a) == ask.end()) ask.push_back(a);
	std::vector<UpnpPlayer> asked(ask.size());
	std::vector<char> found(ask.size(), 0);
	all_at_once(ask.size(), 6000, [&](size_t i) { found[i] = upnp_asked(ask[i], asked[i]); });
	for (size_t i = 0; i < ask.size(); ++i) {
		if (!found[i] || std::any_of(players.begin(), players.end(), [&](const UpnpPlayer& p) { return p.description == asked[i].description; })) continue;
		upnp_remember(asked[i].description);
		players.push_back(asked[i]);
	}
}

bool upnp_at(const std::string& where_in, UpnpPlayer& player, std::string* error) {
	std::string where = where_in;
	while (!where.empty() && std::isspace((unsigned char)where.back())) where.pop_back();
	while (!where.empty() && std::isspace((unsigned char)where.front())) where.erase(where.begin());
	if (where.empty()) {
		say(error, "no address was given");
		return false;
	}
	if (lower(where.substr(0, 7)) == "http://") return upnp_describe(where, player, error);
	if (where.find('/') != std::string::npos || where.find(' ') != std::string::npos) {
		say(error, "\"" + where + "\" is no address of a device on the network (it would look like 192.168.1.20)");
		return false;
	}
	if (upnp_asked(where, player)) return true;
	// Where players of the common makes keep their descriptions.
	static const std::pair<uint16_t, const char*> places[] = {
		{60006, "/upnp/desc/aios_device/aios_device.xml"},      // Denon and Marantz receivers and players (HEOS)
		{8080, "/description.xml"},
		{49152, "/description.xml"},
		{49153, "/description.xml"},
		{1400, "/xml/device_description.xml"},                  // Sonos
		{9000, "/plugins/UPnP/MediaRenderer.xml"},
		{7000, "/description.xml"},
		{8008, "/description.xml"},
		{80, "/description.xml"},
		{80, "/upnp/description.xml"},
		{2870, "/dmr.xml"},                                     // Philips, Pioneer
		{8200, "/rootDesc.xml"},
		{52235, "/dmr/SamsungMRDesc.xml"},                      // Samsung
		{55000, "/dmr/ddd.xml"},                                // Panasonic
	};
	std::string reached;
	for (const auto& [port, path] : places) {
		// A port nobody listens on says so at once; a computer that is not there takes the whole wait.
		std::string why;
		net::Stream probe = net::connect_to(where, port, 700, &why);
		if (!probe.valid()) continue;
		probe.close();
		reached = where;
		if (upnp_describe("http://" + where + ":" + std::to_string(port) + path, player, nullptr)) return true;
	}
	say(error, reached.empty() ? "nothing answered at " + where + " (is the player switched on, and is that its address?)"
	                           : "there is a device at " + where + ", but no description of a player was found at the usual places; if you know the address of its description, give that");
	return false;
}

std::string UpnpAnswer::value(std::string_view name) const { return xml_value(body, name); }

UpnpAnswer upnp_tell(const std::string& address, const std::string& kind, const std::string& action, const std::vector<std::pair<std::string, std::string>>& with, int timeout_ms) {
	UpnpAnswer out;
	std::string order = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	                    "<s:Body><u:" + action + " xmlns:u=\"" + xml_escape(kind) + "\">";
	for (const auto& [name, value] : with) order += "<" + name + ">" + xml_escape(value) + "</" + name + ">";
	order += "</u:" + action + "></s:Body></s:Envelope>";
	HttpAnswer answer;
	std::string why;
	if (!http_ask("POST", address, {{"Content-Type", "text/xml; charset=\"utf-8\""}, {"SOAPACTION", "\"" + kind + "#" + action + "\""}}, order, answer, timeout_ms, &why)) {
		out.what = why;
		return out;
	}
	out.status = answer.status;
	out.body = std::move(answer.body);
	out.own_address = answer.own_address;
	if (out.status == 200) {
		out.ok = true;
		return out;
	}
	// What went wrong, in the player's own number and words.
	out.code = std::atoi(xml_value(out.body, "errorCode").c_str());
	out.what = xml_value(out.body, "errorDescription");
	if (out.what.empty()) out.what = out.code != 0 ? "the player refused (its number for the reason: " + std::to_string(out.code) + ")" : "the player answered " + std::to_string(out.status);
	return out;
}

double upnp_seconds(const std::string& text) {
	// hours:minutes:seconds, the seconds with or without a fraction.
	int hours = 0, minutes = 0;
	double seconds = 0;
	char extra = 0;
	if (text.empty() || !std::isdigit((unsigned char)text[0])) return -1;
	if (std::sscanf(text.c_str(), "%d:%d:%lf%c", &hours, &minutes, &seconds, &extra) != 3 || hours < 0 || minutes < 0 || minutes > 59 || seconds < 0 || seconds >= 60) return -1;
	return hours * 3600.0 + minutes * 60.0 + seconds;
}

std::optional<bool> upnp_offers(const UpnpPlayer& player, const std::string& action, int timeout_ms) {
	if (player.transport_orders.empty()) return {};
	HttpAnswer answer;
	std::string why;
	if (!http_ask("GET", player.transport_orders, {}, {}, answer, timeout_ms, &why) || answer.status != 200 || answer.body.size() > kLargestDescription) return {};
	bool any = false;
	for (const std::string& one : xml_elements(answer.body, "action")) {
		any = true;
		if (xml_value(one, "name") == action) return true;
	}
	if (!any) return {};
	return false;
}

// A name out of a file's tags, as a small machine is to read it: no control characters (XML has none, and some players
// refuse the whole order for one), and not longer than anybody can show.
static std::string shown(const std::string& name) {
	std::string plain = wire::plain_text(name);
	constexpr size_t kLongest = 300;
	if (plain.size() <= kLongest) return xml_escape(plain);
	size_t cut = kLongest;
	while (cut > 0 && ((unsigned char)plain[cut] & 0xC0) == 0x80) --cut;
	return xml_escape(plain.substr(0, cut) + "\u2026");
}

std::string upnp_item(const std::string& address, const std::string& kind, const std::string& title, const UpnpAudio* audio, const UpnpSong* song) {
	std::string about;
	if (audio) {
		if (audio->bytes) about += " size=\"" + std::to_string(audio->bytes) + "\"";
		if (!audio->duration.empty()) about += " duration=\"" + xml_escape(audio->duration) + "\"";
		if (audio->rate) about += " sampleFrequency=\"" + std::to_string(audio->rate) + "\"";
		if (audio->bits) about += " bitsPerSample=\"" + std::to_string(audio->bits) + "\"";
		if (audio->channels) about += " nrAudioChannels=\"" + std::to_string(audio->channels) + "\"";
	}
	std::string of;
	if (song) {
		if (!song->artist.empty()) of += "<dc:creator>" + shown(song->artist) + "</dc:creator><upnp:artist>" + shown(song->artist) + "</upnp:artist>";
		if (!song->album.empty()) of += "<upnp:album>" + shown(song->album) + "</upnp:album>";
		if (!song->picture.empty()) of += "<upnp:albumArtURI>" + xml_escape(song->picture) + "</upnp:albumArtURI>";
	}
	return "<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\">"
	       "<item id=\"0\" parentID=\"-1\" restricted=\"1\"><dc:title>" + shown(title) + "</dc:title>" + of + "<upnp:class>object.item.audioItem." + (song && song->live ? "audioBroadcast" : "musicTrack") + "</upnp:class>"
	       "<res protocolInfo=\"http-get:*:" + xml_escape(kind) + ":" + (audio && !audio->dlna.empty() ? xml_escape(audio->dlna) : "*") + "\"" + about + ">" + xml_escape(address) + "</res></item></DIDL-Lite>";
}

}  // namespace arietta
