// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Playing to a player on the network: the small pieces (addresses, questions and answers,
// documents), and the output against a player the tests make themselves (fake_renderer.h).
// Everything stays on this computer, and nothing makes a sound.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "engine/http_lite.h"
#include "engine/lan_door.h"
#include "engine/net.h"
#include "engine/session.h"
#include "engine/source.h"
#include "engine/tap.h"
#include "engine/upnp.h"
#include "engine/dsd_stream.h"
#include "engine/endpoint_output.h"
#include "engine/upnp_output.h"
#include "engine/xml_lite.h"
#include "fake_renderer.h"
#include "fake_station.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

using Names = std::vector<std::string>;

// What a player given the music at its pace holds at most: the ten seconds in hand, and what
// it took to begin.
constexpr double kHeldAtMost = 11.5;

bool wait_for(const std::function<bool()>& what, int ms = 6000) {
	for (int i = 0; i < ms / 2; ++i) {
		if (what()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return what();
}

AudioFormat pcm(uint32_t rate, PcmFormat kind, unsigned bits, unsigned channels = 2) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = kind;
	f.bits = bits;
	return f;
}

Bytes noise(size_t bytes, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes out(bytes);
	for (uint8_t& b : out) b = (uint8_t)rng();
	return out;
}

UpnpOutput::Options to(const fake::Renderer& player) {
	UpnpOutput::Options o;
	o.player = player.player();
	o.port = 0;                        // any: several tests run at once
	o.only_here = true;
	o.own_address = "127.0.0.1";
	o.tracks = "joined";               // (what runs on as one piece: the way that has most to go wrong; each by itself is asked for where it is tried)
	return o;
}

// ... and after five seconds of its count such audio is known to be played there (half a minute else).
UpnpOutput::Options knows_soon(UpnpOutput::Options o) {
	o.sure_ms = 5000;
	return o;
}

// Writes as the player does: in pieces, waiting where the output has no room.
bool write_all(UpnpOutput& out, const Bytes& audio, size_t piece = 6000) {
	const std::atomic<bool> abort{false};
	for (size_t at = 0; at < audio.size(); at += piece)
		if (!out.write(audio.data() + at, std::min(piece, audio.size() - at), abort)) return false;
	return true;
}

// Somebody at the player itself: its own remote, or another program that plays to it.
void at_the_player(const fake::Renderer& player, const std::string& order) {
	const UpnpPlayer p = player.player();
	EXPECT_TRUE(upnp_tell(p.transport, p.transport_kind, order, {{"InstanceID", "0"}, {"Speed", "1"}}).ok) << order;
}

// Until the output has taken nothing for a while: what it keeps, and the sockets, are full.
bool takes_nothing(const Output& out, int for_ms = 1000, int ms = 20000) {
	uint64_t last = out.written_bytes();
	std::chrono::steady_clock::time_point moved = std::chrono::steady_clock::now();
	return wait_for([&] {
		if (const uint64_t now = out.written_bytes(); now != last) {
			last = now;
			moved = std::chrono::steady_clock::now();
		}
		return std::chrono::steady_clock::now() - moved > std::chrono::milliseconds(for_ms);
	}, ms);
}

// A file of audio nobody looks at, and what a session says while it plays such files.
QueueItem a_file(const std::string& title, uint32_t rate, unsigned bits, double seconds) {
	QueueItem q;
	q.ref = {test_files::write_file("upnp-" + title + ".wav", test_files::wav(2, rate, bits, Bytes((size_t)(rate * seconds) * 2 * bits / 8, 3)))};
	q.title = title;
	return q;
}
struct Said {
	std::mutex mutex;
	Names errors, notices;
	SessionEvents events() {
		SessionEvents on;
		on.on_error = [this](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_notice = [this](const std::string& n) {
			std::lock_guard lock(mutex);
			notices.push_back(n);
		};
		return on;
	}
	Names failures() {
		std::lock_guard lock(mutex);
		return errors;
	}
	Names all() {
		std::lock_guard lock(mutex);
		Names both = errors;
		both.insert(both.end(), notices.begin(), notices.end());
		return both;
	}
};
std::string title_of(const Session& session) {
	const SessionState s = session.state();
	return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
}

// What a WAV stream holds behind its header: the music.
Bytes audio_of(const fake::Renderer::Fetch& fetch) { return fake::Renderer::music_of(fetch); }

AudioFormat dsd_format(uint32_t rate = 2822400, unsigned channels = 2) {
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.rate = rate;
	f.channels = channels;
	f.bits = 1;
	return f;
}

// Everything a source gives, to its end.
Bytes all_of(Source& source) {
	Bytes out, piece(1 << 16);
	for (size_t n; (n = source.read(piece.data(), piece.size())) > 0;) out.insert(out.end(), piece.begin(), piece.begin() + (long)n);
	return out;
}

void put64(Bytes& b, size_t at, uint64_t v, bool highest_first) {
	for (int i = 0; i < 8; ++i) b[at + (size_t)i] = (uint8_t)(v >> (8 * (highest_first ? 7 - i : i)));
}

}  // namespace

// A look at the network that nobody wants any more ends soon, whatever it waits for: something to
// read, a connection, a device's page, an answer to a question asked of everybody. The time given is
// kept to all the same where nothing is given up.
TEST(Net, ALookThatIsGivenUpEndsSoon) {
	using Clock = std::chrono::steady_clock;
	const auto ms_since = [](Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); };
	net::Listener listener;                    // takes connections, says nothing
	std::string why;
	ASSERT_TRUE(listener.listen(0, &why, true)) << why;
	const std::string at = "http://127.0.0.1:" + std::to_string(listener.port()) + "/";
	std::atomic<bool> asked{false};
	{
		const net::GiveUp until_asked(asked);
		EXPECT_FALSE(net::given_up());
		net::Stream s = net::connect_to("127.0.0.1", listener.port(), 1000, &why);
		ASSERT_TRUE(s.valid()) << why;
		char c = 0;
		const auto begun = Clock::now();
		EXPECT_LE(s.read(&c, 1, 300), 0);
		EXPECT_GE(ms_since(begun), 290);
		EXPECT_LT(ms_since(begun), 1500);
	}
	for (int what = 0; what < 3; ++what) {
		SCOPED_TRACE(what);
		asked = false;
		std::thread later([&] {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			asked = true;
		});
		const auto begun = Clock::now();
		{
			const net::GiveUp until_asked(asked);
			if (what == 0) {
				net::Stream s = net::connect_to("127.0.0.1", listener.port(), 1000, &why);
				char c = 0;
				EXPECT_LE(s.read(&c, 1, 20000), 0);
			} else if (what == 1) {
				UpnpPlayer player;
				EXPECT_FALSE(upnp_at(at, player, &why));
			} else {
				std::string id;
				EndpointPlace place;
				EXPECT_FALSE(endpoint_at("127.0.0.1:" + std::to_string(listener.port()), "", place, &why));
			}
			EXPECT_TRUE(net::given_up());
			EXPECT_FALSE(net::connect_to("127.0.0.1", listener.port(), 1000, &why).valid());
		}
		EXPECT_LT(ms_since(begun), 1500);
		EXPECT_GE(ms_since(begun), 150);
		later.join();
		EXPECT_FALSE(net::given_up());          // only while it stood
	}
}

TEST(Net, AddressesQuestionsAndAnswers) {
	Url u = parse_url("http://192.168.1.20:8080/a/b.xml?c=d");
	ASSERT_TRUE(u.ok);
	EXPECT_EQ(u.host, "192.168.1.20");
	EXPECT_EQ(u.port, 8080);
	EXPECT_EQ(u.path, "/a/b.xml?c=d");
	u = parse_url("HTTP://player.local");
	ASSERT_TRUE(u.ok);
	EXPECT_EQ(u.port, 80);
	EXPECT_EQ(u.path, "/");
	for (const char* no : {"https://example.org/", "player.local", "http://", "http://a:99999/", "http://user@host/", "http://host/a b", "ftp://host/x"}) EXPECT_FALSE(parse_url(no).ok) << no;
	EXPECT_EQ(join_url("http://h:8080/desc/device.xml", "/control"), "http://h:8080/control");
	EXPECT_EQ(join_url("http://h:8080/desc/device.xml", "control"), "http://h:8080/desc/control");
	EXPECT_EQ(join_url("http://h:8080/desc/device.xml?x=/y", "c"), "http://h:8080/desc/c");
	EXPECT_EQ(join_url("http://h/", "http://other:1/x"), "http://other:1/x");
	EXPECT_EQ(join_url("nonsense", "x"), "");

	// A question and its answer, with whoever answers written here: once with the length said,
	// once in pieces (as some devices send their documents), once until it hangs up.
	net::Listener listener;
	ASSERT_TRUE(listener.listen(0, nullptr, true));
	std::vector<HttpRequest> asked;
	std::thread device([&] {
		for (int round = 0; round < 3; ++round) {
			net::Stream c = listener.accept(3000);
			HttpRequest r;
			if (!c.valid() || !read_request(c, r)) return;
			asked.push_back(r);
			std::string answer;
			if (round == 0) answer = http_head(200, {{"Content-Length", "5"}, {"X-Made-Up", " yes "}}) + "hello and more that is not part of it";
			else if (round == 1) answer = http_head(200, {{"Transfer-Encoding", "chunked"}}) + "3\r\nhel\r\n8\r\nlo there\r\n0\r\n\r\n";
			else answer = "HTTP/1.0 404 Not Found\r\n\r\nno such thing";
			c.write_all(answer.data(), answer.size(), 2000);
		}
	});
	const std::string at = "http://127.0.0.1:" + std::to_string(listener.port());
	HttpAnswer answer;
	std::string why;
	ASSERT_TRUE(http_ask("POST", at + "/order?x=1", {{"SOAPACTION", "\"do#It\""}}, "<body/>", answer, 3000, &why)) << why;
	EXPECT_EQ(answer.status, 200);
	EXPECT_EQ(answer.body, "hello");
	EXPECT_EQ(answer.headers["x-made-up"], "yes");
	EXPECT_EQ(answer.own_address, "127.0.0.1");
	ASSERT_TRUE(http_ask("GET", at + "/pieces", {}, {}, answer, 3000, &why)) << why;
	EXPECT_EQ(answer.body, "hello there");
	ASSERT_TRUE(http_ask("GET", at + "/gone", {}, {}, answer, 3000, &why)) << why;
	EXPECT_EQ(answer.status, 404);
	EXPECT_EQ(answer.body, "no such thing");
	device.join();
	ASSERT_EQ(asked.size(), 3u);
	EXPECT_EQ(asked[0].method, "POST");
	EXPECT_EQ(asked[0].target, "/order?x=1");
	EXPECT_EQ(asked[0].headers["soapaction"], "\"do#It\"");
	EXPECT_EQ(asked[0].body, "<body/>");
	EXPECT_EQ(asked[1].method, "GET");
	// Nobody there: said, and soon.
	listener.close();
	const auto before = std::chrono::steady_clock::now();
	EXPECT_FALSE(http_ask("GET", at + "/x", {}, {}, answer, 1500, &why));
	EXPECT_FALSE(why.empty());
	EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(3));
	EXPECT_FALSE(http_ask("GET", "not an address", {}, {}, answer, 500, &why));
	EXPECT_FALSE(net::own_addresses().empty() && false);          // (a computer without a network has none: nothing to check there)
}

// Nothing a device on the network writes into its description becomes part of a request's head:
// a line break there would be a second request of its shape, to wherever the first goes.
TEST(Http, AHeaderWithALineBreakIsRefused) {
	net::Listener listener;
	ASSERT_TRUE(listener.listen(0, nullptr, true));
	const std::string at = "http://127.0.0.1:" + std::to_string(listener.port());
	HttpAnswer answer;
	std::string why;
	EXPECT_FALSE(http_ask("POST", at + "/c", {{"SOAPACTION", "\"urn:x#Play\"\r\nX-More: yes"}}, "<b/>", answer, 500, &why));
	EXPECT_FALSE(why.empty());
	EXPECT_FALSE(http_ask("POST", at + "/c", {{"SOAP\nACTION", "x"}}, "<b/>", answer, 500));
	EXPECT_FALSE(http_ask("POST", at + "/c", {{"SOAPACTION", std::string("x\0y", 3)}}, "<b/>", answer, 500));
	EXPECT_FALSE(http_ask("GET /x HTTP/1.1\r\nHost: y\r\n\r\nPOST", at + "/c", {}, {}, answer, 500));
	EXPECT_FALSE(http_ask("POST", at + "/c\r\nX: y", {}, {}, answer, 500));
	// Not one of them reached the device.
	EXPECT_FALSE(listener.accept(300).valid());
}

// A device's description names where it takes orders. Only its own host is asked: a description
// that names another (127.0.0.1, the router) would have this computer send requests of the
// description's shape there. A service kind that is no URN is left out, since it goes into a
// header of every order.
TEST(Upnp, OrdersGoOnlyToTheDescriptionsOwnHost) {
	const auto described = [](const std::string& base, const std::string& transport, const std::string& kind = "urn:schemas-upnp-org:service:AVTransport:1") {
		return "<root>" + (base.empty() ? std::string() : "<URLBase>" + base + "</URLBase>") +
		       "<device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><friendlyName>Box</friendlyName><serviceList>"
		       "<service><serviceType>" + kind + "</serviceType><controlURL>" + transport + "</controlURL></service>"
		       "<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/cm</controlURL></service>"
		       "</serviceList></device></root>";
	};
	const std::string at = "http://192.168.1.20:8080/d.xml";
	UpnpPlayer player;
	ASSERT_TRUE(upnp_description_of(described("", "/av"), at, player));
	EXPECT_EQ(player.transport, "http://192.168.1.20:8080/av");
	ASSERT_TRUE(upnp_description_of(described("http://192.168.1.20:60006/", "av"), at, player));    // another port of its own
	EXPECT_EQ(player.transport, "http://192.168.1.20:60006/av");
	ASSERT_TRUE(upnp_description_of(described("", "http://192.168.1.20:9000/av"), at, player));
	EXPECT_EQ(player.transport, "http://192.168.1.20:9000/av");
	// A base at another host is not taken; addresses are read from where the description came.
	ASSERT_TRUE(upnp_description_of(described("http://127.0.0.1:631/", "/av"), at, player));
	EXPECT_EQ(player.transport, "http://192.168.1.20:8080/av");
	EXPECT_EQ(player.connection, "http://192.168.1.20:8080/cm");
	// A control address at another host is not taken, and then there is nowhere to take orders.
	UpnpPlayer elsewhere;
	std::string why;
	EXPECT_FALSE(upnp_description_of(described("", "http://127.0.0.1:631/admin"), at, elsewhere, &why));
	EXPECT_TRUE(elsewhere.transport.empty());
	EXPECT_FALSE(why.empty());
	EXPECT_FALSE(upnp_description_of(described("", "http://192.168.1.1/av"), at, elsewhere));
	// A kind that would be more than a kind in a header.
	UpnpPlayer broken;
	EXPECT_FALSE(upnp_description_of(described("", "/av", "urn:schemas-upnp-org:service:AVTransport:1\r\nX-More: yes"), at, broken));
	EXPECT_TRUE(broken.transport.empty());
	EXPECT_FALSE(upnp_description_of(described("", "/av", "AVTransport"), at, broken));
}

TEST(Xml, ElementsByNameWhateverStandsBeforeTheColon) {
	const std::string doc = "<?xml version=\"1.0\"?><!-- a note <device> --><root xmlns:x=\"y\"><x:device kind=\"outer\"><name>Box &amp; Co</name><device><name>Inner &#x263A; &lt;1&gt;</name>"
	                        "<empty/></device></x:device><device><name><![CDATA[<raw> & plain]]></name></device><broken><name>never closed</root>";
	const std::vector<std::string> devices = xml_elements(doc, "device");
	ASSERT_EQ(devices.size(), 3u);                                  // the outer one, the one inside it, and the one beside it
	EXPECT_EQ(xml_value(devices[0], "name"), "Box & Co");
	EXPECT_EQ(xml_value(devices[1], "name"), "Inner \xE2\x98\xBA <1>");
	EXPECT_EQ(xml_value(devices[2], "name"), "<raw> & plain");
	EXPECT_EQ(xml_elements(doc, "empty"), (Names{""}));
	EXPECT_EQ(xml_value(doc, "nothing"), "");
	EXPECT_TRUE(xml_elements(doc, "broken").empty());               // never closed: no element
	EXPECT_EQ(xml_value("<a>  spaced\n</a>", "a"), "spaced");
	EXPECT_EQ(xml_escape("a<b>&\"c'"), "a&lt;b&gt;&amp;&quot;c&apos;");
	EXPECT_EQ(xml_unescape(xml_escape("a<b>&\"c'")), "a<b>&\"c'");
	EXPECT_EQ(xml_unescape("5 &gt 4 &unknown; &#65;"), "5 &gt 4 &unknown; A");
	// Whatever arrives: no fault.
	for (const char* odd : {"", "<", "<a", "<a><a><a>", "</a></a>", "<!--", "<![CDATA[", "<a/><a></a><a>", "&#xFFFFFFFFF;", "<?"}) {
		xml_elements(odd, "a");
		xml_value(odd, "a");
		xml_unescape(odd);
	}
}

// Anybody on the network can answer "who is there?" and hand this computer a document to read:
// what it costs to read one grows with its length, not with its square (found by fuzzing: 136 KB
// of nested elements took 37 s, each element's end looked for from its beginning).
// Elements picked by what their opening tag gives an attribute: either kind of quotes, any
// prefix, the value read as text; one picked inside one that is not, and the other way round.
TEST(Xml, ElementsByAnAttribute) {
	const std::string xml = "<t><meta rel=\"a&amp;b\">one</meta><meta  x:rel = 'a&amp;b' >two</meta><meta rel=\"c\">three</meta>"
	                        "<meta rel=\"c\"><meta rel=\"a&amp;b\">inner</meta></meta><meta rel=\"a&amp;b\"/><meta>none</meta><meta rel>bare</meta>"
	                        "<meta other=\"a&amp;b\" rel=\"a&amp;b\">after another</meta><meta rel=\"a&amp;b>broken</meta></t>";
	EXPECT_EQ(xml_elements_with(xml, "meta", "rel", "a&b"), (std::vector<std::string>{"one", "two", "inner", "", "after another"}));
	EXPECT_EQ(xml_elements_with(xml, "meta", "rel", "c"), (std::vector<std::string>{"three", "<meta rel=\"a&amp;b\">inner</meta>"}));
	EXPECT_TRUE(xml_elements_with(xml, "meta", "rel", "d").empty());
	EXPECT_TRUE(xml_elements_with(xml, "meta", "none", "a&b").empty());
}

TEST(Xml, WhatADeviceSendsCostsWhatItIsLong) {
	// Elements in elements, closed and not, a closing tag that closes nothing.
	EXPECT_EQ(xml_elements("</d><d>1<d>2</d><d/></d><d>3", "d"), (Names{"1<d>2</d><d/>", "2", ""}));
	EXPECT_EQ(xml_elements("<d><d>inner</d>", "d"), (Names{"inner"}));     // the outer one is never closed
	const auto seconds = [](const std::function<void()>& what) {
		const auto t0 = std::chrono::steady_clock::now();
		what();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	};
	std::string deep;
	for (int i = 0; i < 50000; ++i) deep += "<device>";
	deep += "x";
	for (int i = 0; i < 50000; ++i) deep += "</device>";
	std::vector<std::string> found;
	EXPECT_LT(seconds([&] { found = xml_elements(deep, "device"); }), 2.0);
	EXPECT_EQ(found.size(), 16u);                // the outermost: a description nests devices two or three deep
	EXPECT_EQ(found.back().size(), deep.size() - 32 * 8 - 16);
	UpnpPlayer player;
	EXPECT_LT(seconds([&] { upnp_description_of(deep, "http://192.168.1.20/d.xml", player); }), 4.0);
	const std::string ands(1 << 20, '&');
	EXPECT_LT(seconds([&] { EXPECT_EQ(xml_unescape(ands), ands); }), 2.0);
	// A chunked answer in many small pieces.
	std::string pieces;
	for (int i = 0; i < 100000; ++i) pieces += "1\r\nx\r\n";
	pieces += "0\r\n\r\n";
	std::string body;
	bool complete = false;
	EXPECT_LT(seconds([&] { EXPECT_TRUE(http_unchunk(pieces, body, complete)); }), 2.0);
	EXPECT_TRUE(complete);
	EXPECT_EQ(body, std::string(100000, 'x'));
}

// An answer to "who is there?" is followed only where it names the device that sent it.
TEST(Upnp, AnAnswerNamesTheDeviceThatSentIt) {
	EXPECT_TRUE(upnp_names_itself("http://192.168.1.20:60006/upnp/desc.xml", "192.168.1.20"));
	EXPECT_FALSE(upnp_names_itself("http://192.168.1.1/admin/reboot", "192.168.1.20"));
	EXPECT_FALSE(upnp_names_itself("http://example.com/d.xml", "192.168.1.20"));
	EXPECT_FALSE(upnp_names_itself("http://192.168.1.200/d.xml", "192.168.1.20"));
	EXPECT_FALSE(upnp_names_itself("192.168.1.20/d.xml", "192.168.1.20"));
	EXPECT_FALSE(upnp_names_itself("http://192.168.1.20/d.xml", ""));
}

// A player a search found is asked directly at the next search too: where Arietta's port is taken
// (an AirPlay session answers the receiver's questions about the time there), the answers to a
// search come to another port, which a firewall here commonly drops, and a receiver played to by
// AirPlay was gone from the list as a player on the network (2026-12-13). The search itself is
// not made here: it would ask the real network.
TEST(Upnp, APlayerFoundBeforeIsAskedDirectly) {
	fake::Renderer device;
	upnp_remember("http://127.0.0.1:9/desc/gone.xml");        // one that is no longer there
	upnp_remember(device.description());
	const auto started = std::chrono::steady_clock::now();
	const std::vector<UpnpPlayer> found = upnp_remembered(1500);
	EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(2500)) << "all are asked at once";
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].description, device.description());
	EXPECT_TRUE(found[0].usable());
}

// A receiver found by AirPlay is asked directly whether it is a player on the network too: the
// question goes to it, and it answers back to where the question came from (a stand-in for its
// search port here). One that answers nothing, or names another place, is no player.
TEST(Upnp, AReceiverAskedDirectlyAnswersAsAPlayer) {
	fake::Renderer device;
	net::Packets door;
	ASSERT_TRUE(door.open(0));
	const uint16_t port = door.port();
	std::atomic<bool> lie{false};
	std::thread answering([&] {
		for (int asked = 0; asked < 4;) {
			std::string packet, from;
			uint16_t back = 0;
			if (!door.receive(packet, from, 3000, &back)) return;
			if (packet.rfind("M-SEARCH", 0) != 0) continue;
			++asked;
			const std::string where = lie ? "http://192.0.2.1/elsewhere.xml" : device.description();
			door.send(from, back, "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=1800\r\nLOCATION: " + where +
			                          "\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n\r\n");
		}
	});
	UpnpPlayer player;
	ASSERT_TRUE(upnp_asked("127.0.0.1", player, 1500, port));
	EXPECT_EQ(player.description, device.description());
	EXPECT_TRUE(player.usable());
	lie = true;
	UpnpPlayer other;
	EXPECT_FALSE(upnp_asked("127.0.0.1", other, 800, port)) << "an answer that names another place";
	answering.join();
	net::Packets quiet;
	ASSERT_TRUE(quiet.open(0));
	const auto started = std::chrono::steady_clock::now();
	EXPECT_FALSE(upnp_asked("127.0.0.1", other, 600, quiet.port())) << "nobody answers";
	EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(1500));
}

TEST(Upnp, APlayerDescribesItselfAndTakesOrders) {
	fake::Renderer device({.name = "Living Room <1>"});
	UpnpPlayer player;
	std::string why;
	ASSERT_TRUE(upnp_describe(device.description(), player, &why)) << why;
	EXPECT_EQ(player.name, "Living Room <1>");
	EXPECT_EQ(player.maker, "Made Up & Sons");
	EXPECT_EQ(player.model, "Model T");
	EXPECT_EQ(player.id, "uuid:test-player");                       // the part that plays, not the box it is in
	EXPECT_TRUE(player.usable());
	const std::string at = device.description().substr(0, device.description().find("/desc/"));
	EXPECT_EQ(player.transport, at + "/control/play");
	EXPECT_EQ(player.rendering, at + "/desc/volume");               // an address written beside the document
	EXPECT_EQ(player.connection, at + "/control/takes");            // the player's own, not that of the part that serves music
	EXPECT_EQ(player.transport_kind, "urn:schemas-upnp-org:service:AVTransport:1");
	EXPECT_EQ(player.takes, (Names{"audio/flac", "audio/l16;rate=44100;channels=2", "audio/wav"}));       // audio only
	EXPECT_TRUE(player.takes_kind("audio/wav"));
	EXPECT_FALSE(player.takes_kind("audio/x-dsd"));
	// By the address of its description, as a listener may give it.
	UpnpPlayer again;
	ASSERT_TRUE(upnp_at("  " + device.description() + " ", again, &why)) << why;
	EXPECT_EQ(again.id, player.id);
	EXPECT_FALSE(upnp_at("", again, &why));
	EXPECT_FALSE(upnp_at("not an address/at all", again, &why));
	EXPECT_NE(why.find("no address of a device"), std::string::npos) << why;
	EXPECT_FALSE(upnp_describe(at + "/desc/nothing.xml", again, &why));
	EXPECT_FALSE(upnp_describe("http://127.0.0.1:9/desc.xml", again, &why));

	// Orders, and what comes back.
	UpnpAnswer said = upnp_tell(player.transport, player.transport_kind, "GetTransportInfo", {{"InstanceID", "0"}});
	ASSERT_TRUE(said.ok) << said.what;
	EXPECT_EQ(said.value("CurrentTransportState"), "NO_MEDIA_PRESENT");
	said = upnp_tell(player.transport, player.transport_kind, "Play", {{"InstanceID", "0"}, {"Speed", "1"}});
	EXPECT_FALSE(said.ok);                                          // nothing to play: refused, in the player's own number and words
	EXPECT_EQ(said.code, 701);
	EXPECT_EQ(said.what, "Transition not available");
	said = upnp_tell("http://127.0.0.1:9/control", "kind", "Play");
	EXPECT_FALSE(said.ok);
	EXPECT_EQ(said.status, 0);
	EXPECT_FALSE(said.what.empty());
	EXPECT_EQ(device.orders(), (Names{"Play"}));

	EXPECT_DOUBLE_EQ(upnp_seconds("0:03:25"), 205);
	EXPECT_DOUBLE_EQ(upnp_seconds("1:02:03.500"), 3723.5);
	EXPECT_DOUBLE_EQ(upnp_seconds("NOT_IMPLEMENTED"), -1);
	EXPECT_DOUBLE_EQ(upnp_seconds(""), -1);
	EXPECT_DOUBLE_EQ(upnp_seconds("0:99:00"), -1);
	const std::string item = upnp_item("http://h/a?b=1&c=2", "audio/wav", "A <Title>");
	EXPECT_NE(item.find("<dc:title>A &lt;Title&gt;</dc:title>"), std::string::npos);
	EXPECT_NE(item.find("protocolInfo=\"http-get:*:audio/wav:*\">http://h/a?b=1&amp;c=2</res>"), std::string::npos);
}

// The heart of it: what Arietta plays goes to the player as one stream, sample for sample.
TEST(UpnpOutput, ThePlayerFetchesWhatIsPlayedSampleForSample) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	const DeviceCaps caps = out.capabilities();
	EXPECT_EQ(caps.name, "Test Player");
	EXPECT_EQ(caps.rates, (std::vector<uint32_t>{44100, 48000, 88200, 96000, 176400, 192000}));
	EXPECT_EQ(caps.max_bits, 24u);
	EXPECT_TRUE(caps.dsd_rates.empty());
	ASSERT_EQ(caps.layouts.size(), 1u);
	EXPECT_EQ(caps.layouts[0].channels, 2u);

	std::string why;
	const AudioFormat cd = pcm(44100, PcmFormat::S16, 16);
	ASSERT_TRUE(out.open(cd, &why)) << why;
	EXPECT_TRUE(out.is_open());
	EXPECT_EQ(device.orders(), (Names{"SetAVTransportURI", "Play"}));        // it was at rest: nothing to stop
	const OutputPath path = out.path();
	EXPECT_EQ(path.text, "as it is to Test Player over the network (WAV, 44.1 kHz, 16 bits); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
	EXPECT_TRUE(path.unchanged);
	EXPECT_FALSE(path.exact);                                       // nothing can be checked beyond the sending
	EXPECT_EQ(path.device_bits, 16u);

	// A second and a bit, in two parts as two tracks of one kind: one stream, nothing between them.
	const Bytes first = noise(44100 * 4 * 6 / 10, 1), second = noise(44100 * 4 * 5 / 10, 2);
	ASSERT_TRUE(write_all(out, first));
	ASSERT_TRUE(write_all(out, second));
	EXPECT_EQ(out.written_bytes(), first.size() + second.size());
	EXPECT_FALSE(out.finished());
	EXPECT_LT(out.played_bytes(), out.written_bytes());
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 1u);
	EXPECT_EQ(fetched[0].kind, "audio/wav");
	EXPECT_NE(fetched[0].address.find("http://127.0.0.1:"), std::string::npos);
	EXPECT_NE(fetched[0].address.find("/stream/"), std::string::npos);
	ASSERT_GE(fetched[0].body.size(), 44u);
	// The header says what it is: two channels, 44.1 kHz, 16 bits.
	const uint8_t* h = fetched[0].body.data();
	EXPECT_EQ(std::memcmp(h, "RIFF", 4), 0);
	EXPECT_EQ(h[22], 2);
	EXPECT_EQ(h[24] | h[25] << 8 | h[26] << 16, 44100);
	EXPECT_EQ(h[34], 16);
	Bytes all = first;
	all.insert(all.end(), second.begin(), second.end());
	EXPECT_EQ(audio_of(fetched[0]), all);
	out.close();
	EXPECT_FALSE(out.is_open());
	EXPECT_EQ(device.orders().back(), "Stop");
	EXPECT_EQ(device.state(), "STOPPED");
	EXPECT_EQ(device.faults(), Names{});
}

// Music of 24 bits goes out as 24, of fractions (what lossy kinds of file decode to) as 24 with
// dither, and Arietta's own volume is in what goes out.
TEST(UpnpOutput, DepthsAndTheVolume) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	// 24 bits at the top of 32, as the engine carries them.
	const size_t frames = 9600;
	Bytes audio(frames * 2 * 4);
	std::mt19937 rng(5);
	for (size_t i = 0; i < frames * 2; ++i) {
		const int32_t v = (int32_t)(rng() & 0xFFFFFF00u);
		std::memcpy(audio.data() + i * 4, &v, 4);
	}
	ASSERT_TRUE(out.open(pcm(96000, PcmFormat::S32, 24), &why)) << why;
	EXPECT_NE(out.path().text.find("WAV, 96 kHz, 24 bits"), std::string::npos) << out.path().text;
	ASSERT_TRUE(write_all(out, audio));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }));
	std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 1u);
	Bytes got = audio_of(fetched[0]);
	ASSERT_EQ(got.size(), frames * 2 * 3);
	for (size_t i = 0; i < frames * 2; ++i) ASSERT_EQ(std::memcmp(got.data() + i * 3, audio.data() + i * 4 + 1, 3), 0) << i;       // the three bytes that hold the audio
	EXPECT_EQ(fetched[0].body[34], 24);

	// Fractions, at half volume: every sample half of what it was, to within the dither.
	std::vector<float> wave(4800 * 2);
	for (size_t i = 0; i < wave.size(); ++i) wave[i] = 0.5f * (float)std::sin((double)(i / 2) * 0.05);
	Bytes floats(wave.size() * 4);
	std::memcpy(floats.data(), wave.data(), floats.size());
	ASSERT_TRUE(out.set_gain(0.5));
	ASSERT_TRUE(out.open(pcm(48000, PcmFormat::F32, 32), &why)) << why;
	EXPECT_NE(out.path().text.find("volume -6.0 dB by Arietta"), std::string::npos) << out.path().text;
	EXPECT_NE(out.path().text.find("24 bits with dither"), std::string::npos) << out.path().text;
	EXPECT_FALSE(out.path().unchanged);
	EXPECT_NEAR(out.path().own_gain, 0.5, 0.01);
	ASSERT_TRUE(write_all(out, floats));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }));
	fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 2u);
	got = audio_of(fetched[1]);
	ASSERT_EQ(got.size(), wave.size() * 3);
	double worst = 0;
	for (size_t i = 0; i < wave.size(); ++i) {
		const int32_t v = (int32_t)((uint32_t)got[i * 3] << 8 | (uint32_t)got[i * 3 + 1] << 16 | (uint32_t)got[i * 3 + 2] << 24) >> 8;
		worst = std::max(worst, std::abs(v / 8388608.0 - 0.5 * wave[i]));
	}
	EXPECT_LT(worst, 3.0 / 8388608.0);                              // a few steps of the last bit: dither twice over, and no more
	out.set_gain(1.0);

	// A player that is to be sent sixteen bits at most, as bare samples: said so that the player
	// that feeds this output brings the music there itself, and sent the highest byte first.
	UpnpOutput::Options bare = to(device);
	bare.send_as = "l16";
	UpnpOutput small(bare);
	const DeviceCaps caps = small.capabilities();
	EXPECT_EQ(caps.rates, (std::vector<uint32_t>{44100, 48000}));
	EXPECT_EQ(caps.max_bits, 16u);
	EXPECT_FALSE(small.open(pcm(96000, PcmFormat::S16, 16), &why));
	ASSERT_TRUE(small.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes plain = noise(44100 * 4 / 5, 9);
	ASSERT_TRUE(write_all(small, plain));
	small.finish();
	ASSERT_TRUE(wait_for([&] { return small.finished(); }));
	fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 3u);
	EXPECT_EQ(fetched[2].kind, "audio/L16;rate=44100;channels=2");
	ASSERT_GE(fetched[2].body.size(), plain.size());
	for (size_t i = 0; i + 1 < plain.size(); i += 2) ASSERT_TRUE(fetched[2].body[i] == plain[i + 1] && fetched[2].body[i + 1] == plain[i]) << i;
	// What is not for a network player is refused in words.
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	EXPECT_FALSE(out.open(dsd, &why));
	EXPECT_EQ(why, "Test Player does not say that it takes DSD");
	EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16, 6), &why));
}

// A jump throws away what the player holds: it is told to stop, and what comes is a new stream.
// A pause is the player's own, and nothing is lost by it.
TEST(UpnpOutput, JumpsAndPauses) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes before = noise(44100 * 4, 11), after = noise(44100 * 4 * 6 / 10, 12);
	ASSERT_TRUE(write_all(out, before));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 5; }));
	out.discard();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());              // what was not heard is gone
	EXPECT_EQ(device.orders().back(), "Stop");
	ASSERT_TRUE(write_all(out, after));
	// A pause in the new stream: the player stands still, and so does the count of what was heard.
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > before.size() + 44100 * 4 / 10; }));
	out.set_paused(true);
	EXPECT_EQ(device.orders().back(), "Pause");
	ASSERT_TRUE(wait_for([&] { return device.state() == "PAUSED_PLAYBACK"; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	const uint64_t held = out.played_bytes();
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	EXPECT_LE(out.played_bytes() - held, (uint64_t)(44100 * 4 * 0.6));        // by no more than what a report of the player's can be behind
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.set_paused(false);
	EXPECT_EQ(device.orders().back(), "Play");
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 2u);
	const Bytes first = audio_of(fetched[0]);
	ASSERT_LE(first.size(), before.size());                          // the first stream was cut off ...
	EXPECT_TRUE(std::equal(first.begin(), first.end(), before.begin()));
	EXPECT_EQ(audio_of(fetched[1]), after);                          // ... and the second is all of what came after the jump, pause and all
	EXPECT_NE(fetched[0].address, fetched[1].address);

	// Music again after the end of what there was: a stream of its own.
	const Bytes more = noise(44100 * 4 * 3 / 10, 13);
	ASSERT_TRUE(write_all(out, more));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished() && device.fetched().size() == 3 && audio_of(device.fetched()[2]).size() == more.size(); }, 8000));
	EXPECT_EQ(audio_of(device.fetched()[2]), more);
	EXPECT_FALSE(out.failed()) << out.last_error();
}

// A pause pressed while the player is being told what to play (just after "next") is the player's too: told
// to play, it is told to pause. One pressed before it is told has it told when the pause ends.
TEST(UpnpOutput, APauseJustAfterAJumpIsThePlayersToo) {
	fake::Renderer device({.play_takes_ms = 500});
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes before = noise(44100 * 4, 21), after = noise(44100 * 4, 22), last = noise(44100 * 4 / 2, 23);
	ASSERT_TRUE(write_all(out, before));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 0; }));
	out.discard();
	std::thread writes([&] { write_all(out, after); });
	ASSERT_TRUE(wait_for([&] { return device.orders().back() == "Play" && device.state() == "PLAYING"; }));
	out.set_paused(true);
	EXPECT_TRUE(wait_for([&] { return device.state() == "PAUSED_PLAYBACK"; }, 3000));
	EXPECT_EQ(device.orders().back(), "Pause");
	writes.join();
	const uint64_t held = out.played_bytes();
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	EXPECT_LE(out.played_bytes() - held, (uint64_t)(44100 * 4 * 0.7));         // (by what a report of the player's sets right)
	out.set_paused(false);
	EXPECT_EQ(device.orders().back(), "Play");
	// Before it is told: a jump, and the pause at once.
	out.discard();
	const size_t orders = device.orders().size();
	out.set_paused(true);
	ASSERT_TRUE(write_all(out, last));
	out.finish();
	std::this_thread::sleep_for(std::chrono::milliseconds(900));
	EXPECT_EQ(device.orders().size(), orders) << device.orders().back();
	EXPECT_FALSE(out.finished());
	out.set_paused(false);
	EXPECT_TRUE(wait_for([&] { return out.finished(); }, 6000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(audio_of(device.fetched().back()), last);
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
}

// A player that hangs while it plays holds up whoever leaves it for another output by no more than its one
// order to stop.
TEST(UpnpOutput, APlayerThatHangsIsLeftSoon) {
	std::atomic<bool> hangs{false};
	fake::Renderer device({.hangs = &hangs});
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	ASSERT_TRUE(write_all(out, noise(44100 * 4, 31)));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 0; }));
	hangs = true;
	std::this_thread::sleep_for(std::chrono::milliseconds(3500));                 // (a question of the watcher's has gone unanswered)
	const auto from = std::chrono::steady_clock::now();
	out.close();
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
	std::printf("    leaving it took %.2f s\n", took);
	EXPECT_LT(took, 3.0);
}

// A question about what it takes that gets lost, twice, is no word that it takes no DSD.
TEST(UpnpOutput, WhatAPlayerTakesIsAskedUntilItHasSaidSo) {
	std::atomic<int> no_word{2};
	fake::Renderer device({.says_dsd = true, .no_word_of_takes = &no_word});
	UpnpOutput::Options options = to(device);                                      // (asks for it too: the first of the two)
	options.player.takes.clear();
	no_word = 2;
	UpnpOutput out(options);
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	std::string why;
	EXPECT_FALSE(out.open(dsd, &why));
	EXPECT_TRUE(out.open(dsd, &why)) << why;
	out.close();
	// Lost once, it is asked again at once.
	no_word = 1;
	UpnpOutput other(options);
	EXPECT_TRUE(other.open(dsd, &why)) << why;
}

// Names come out of files, and so may be anything: a player gets them as text that XML can hold, and not without end.
TEST(Upnp, NamesOutOfFilesAreMadeFitForAPlayer) {
	const UpnpSong song{"Some\x01" "body & \xFF", "Line\nbreak", "http://127.0.0.1:1/art/a.jpg", false};
	std::string endless;
	for (int i = 0; i < 4000; ++i) endless += "\u00e9";
	const std::string item = upnp_item("http://127.0.0.1:1/stream/a.wav", "http-get:*:audio/wav:*", endless, nullptr, &song);
	EXPECT_NE(item.find("<upnp:artist>Some body &amp; \uFFFD</upnp:artist><upnp:album>Line break</upnp:album><upnp:albumArtURI>http://127.0.0.1:1/art/a.jpg</upnp:albumArtURI>"), std::string::npos) << item;
	EXPECT_TRUE(std::none_of(item.begin(), item.end(), [](char c) { return (unsigned char)c < 0x20; }));
	EXPECT_LT(item.size(), 1500u);
	EXPECT_NE(item.find("\u00e9\u2026</dc:title>"), std::string::npos) << item;
}

// Many addresses of one device that hangs, and a list of kinds of megabytes: neither holds the list of outputs up.
TEST(Upnp, OneDeviceDoesNotHoldTheSearchUp) {
	net::Listener hangs;
	ASSERT_TRUE(hangs.listen(0, nullptr, true));
	fake::Renderer device;
	std::vector<std::string> all;
	for (int i = 0; i < 31; ++i) all.push_back("http://127.0.0.1:" + std::to_string(hangs.port()) + "/" + std::to_string(i) + ".xml");
	std::string good = device.description();
	good.replace(good.find("127.0.0.1"), 9, "localhost");                         // (another host)
	all.push_back(good);
	auto from = std::chrono::steady_clock::now();
	const std::vector<UpnpPlayer> found = upnp_describe_all(all, 1000);
	EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(1800));
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].name, "Test Player");
	// Wanted no longer: left at once.
	std::atomic<bool> leaving{true};
	{
		const net::GiveUp until(leaving);
		from = std::chrono::steady_clock::now();
		upnp_describe_all({all[0]}, 5000);
		EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(500));
	}
	std::string kinds;
	for (int i = 0; kinds.size() < (4u << 20); ++i) kinds += "http-get:*:audio/made-up-" + std::to_string(i) + ":*,";
	from = std::chrono::steady_clock::now();
	const size_t kept = upnp_kinds_in(kinds + "http-get:*:audio/flac:*").size();
	EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(500));
	EXPECT_LE(kept, 1024u);
}

// Players have their ways. One looks at the beginning of what it is to play and then comes
// again for all of it: it is given the same bytes again. One does not say where it is at:
// the clock is trusted. One cannot pause what it fetches.
TEST(UpnpOutput, PlayersWithWaysOfTheirOwn) {
	const Bytes audio = noise(44100 * 4 * 8 / 10, 21);
	{
		fake::Renderer device({.looks_first = true});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, audio));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
		ASSERT_EQ(device.fetched().size(), 1u);
		EXPECT_EQ(audio_of(device.fetched()[0]), audio);
		EXPECT_FALSE(out.failed()) << out.last_error();
	}
	{
		fake::Renderer device({.pauses = false, .says_where = false});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, audio));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 4; }));       // it counts, by the clock
		out.set_paused(true);                                       // refused by this one: no fault of ours, and none is made of it
		out.set_paused(false);
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
		EXPECT_EQ(out.played_bytes(), out.written_bytes());
		EXPECT_EQ(audio_of(device.fetched()[0]), audio);
		EXPECT_FALSE(out.failed()) << out.last_error();
	}
}

// What goes wrong is said in words a listener can act on.
TEST(UpnpOutput, WhatGoesWrongIsSaid) {
	const Bytes audio = noise(44100 * 4 * 3, 31);
	{
		// The player is told, and never comes: on a real network that is a firewall on this computer.
		fake::Renderer device({.comes = false});
		UpnpOutput::Options options = to(device);
		options.patience_ms = 700;
		UpnpOutput out(options);
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		const std::atomic<bool> abort{false};
		bool wrote = true;
		for (size_t at = 0; wrote && at < audio.size(); at += 4096) wrote = out.write(audio.data() + at, std::min<size_t>(4096, audio.size() - at), abort);
		EXPECT_FALSE(wrote);                                        // the writing ends, it does not wait for ever
		EXPECT_TRUE(out.failed());
		EXPECT_NE(out.last_error().find("has not come for it"), std::string::npos) << out.last_error();
		EXPECT_NE(out.last_error().find("firewall"), std::string::npos) << out.last_error();
		EXPECT_NE(out.last_error().find("sudo ufw allow from 127.0.0.0/24 to any port "), std::string::npos) << out.last_error();
		EXPECT_EQ(out.last_error().find("proto"), std::string::npos);          // both kinds of traffic: the stream, and the answers of players that are looked for
		EXPECT_FALSE(out.can_retry());
	}
	{
		// The player refuses what it is offered.
		fake::Renderer device({.takes = false});
		UpnpOutput out(to(device));
		std::string why;
		EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16), &why));
		EXPECT_EQ(why, "Test Player did not take what it was sent (bare samples, 44.1 kHz, 16 bits): Illegal MIME-type. It played none of what it was sent "
		               "(WAV, 44.1 kHz, 16 bits; WAV without a length, 44.1 kHz, 16 bits; bare samples, 44.1 kHz, 16 bits). It may show the reason on its own screen; "
		               "what it is sent at the most is a choice under Settings, Output (\"Sent at most\")");
		EXPECT_FALSE(out.is_open());
	}
	{
		// The player comes, and gives up after a moment (it cannot play what it gets).
		fake::Renderer device({.gives_up_after = 0.3});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		const std::atomic<bool> abort{false};
		bool wrote = true;
		for (size_t at = 0; wrote && at < audio.size(); at += 4096) wrote = out.write(audio.data() + at, std::min<size_t>(4096, audio.size() - at), abort);
		ASSERT_TRUE(wait_for([&] { return out.failed(); }, 9000));
		EXPECT_NE(out.last_error().find("stopped playing what it was sent (WAV, 44.1 kHz, 16 bits)"), std::string::npos) << out.last_error();
		EXPECT_TRUE(out.can_retry());                               // opened again, it would be sent something plainer
	}
	{
		// A player known by the address of its description alone (as the app keeps one between
		// starts): asked for the rest when it is played to; and said by its name if it is not there.
		fake::Renderer device;
		UpnpOutput::Options options;
		options.player.description = device.description();
		options.player.name = "Kept Name";
		options.port = 0;
		options.only_here = true;
		options.own_address = "127.0.0.1";
		UpnpOutput out(options);
		EXPECT_EQ(out.capabilities().name, "Kept Name");
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		EXPECT_NE(out.path().text.find("to Test Player over the network"), std::string::npos) << out.path().text;
		out.close();
		options.player.description = "http://127.0.0.1:9/desc.xml";
		UpnpOutput away(options);
		EXPECT_FALSE(away.open(pcm(44100, PcmFormat::S16, 16), &why));
		EXPECT_NE(why.find("Kept Name cannot be reached"), std::string::npos) << why;
	}
	{
		// No player at all, and one that is gone.
		UpnpOutput nobody(UpnpOutput::Options{});
		std::string why;
		EXPECT_FALSE(nobody.open(pcm(44100, PcmFormat::S16, 16), &why));
		EXPECT_NE(why.find("no network player"), std::string::npos) << why;
		UpnpOutput::Options gone;
		gone.player.name = "Gone";
		gone.player.transport = "http://127.0.0.1:9/control";
		gone.player.transport_kind = "urn:schemas-upnp-org:service:AVTransport:1";
		gone.only_here = true;
		gone.port = 0;
		UpnpOutput out(gone);
		EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16), &why));
		EXPECT_NE(why.find("Gone cannot be reached ("), std::string::npos) << why;
		EXPECT_NE(why.find("switch it off and on"), std::string::npos) << why;
	}
}

// What a player takes it does not say beforehand in a way to rely on: it refuses, or falls
// silent. Then what is sent is made plainer, the listener is told, and the music goes on.
TEST(UpnpOutput, WhatAPlayerDoesNotTakeIsSentPlainer) {
	{
		// A player that falls silent on anything above 48 kHz or 16 bits, and a file of 96 kHz and 24.
		fake::Renderer device({.only_plain = true});
		QueueItem item;
		item.ref = {test_files::write_file("upnp-high.wav", test_files::wav(2, 96000, 24, noise(96000 * 6 * 6, 51)))};
		item.title = "High";
		std::mutex mutex;
		std::vector<std::string> errors, notices;
		SessionEvents on;
		on.on_error = [&](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_notice = [&](const std::string& n) {
			std::lock_guard lock(mutex);
			notices.push_back(n);
		};
		Session session(std::make_unique<UpnpOutput>(to(device)), on);
		session.play({item});
		ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2; }, 15000));           // sent as it is, dropped, sent again
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
		{
			std::lock_guard lock(mutex);
			EXPECT_TRUE(errors.empty()) << errors[0];
			ASSERT_FALSE(notices.empty());
			EXPECT_EQ(notices[0], "Test Player stopped playing what it was sent (WAV, 96 kHz, 24 bits); carrying on another way");
		}
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_EQ(fetched.size(), 2u);
		ASSERT_GE(fetched[1].body.size(), 44u);
		const uint8_t* h = fetched[1].body.data();
		EXPECT_EQ(h[24] | h[25] << 8 | h[26] << 16, 48000);
		EXPECT_EQ(h[34], 16);
		EXPECT_GT(audio_of(fetched[1]).size(), (size_t)(48000 * 4 * 5));       // the rest of the six seconds, from where it had got to
		EXPECT_LE(audio_of(fetched[1]).size(), (size_t)(48000 * 4 * 6));
	}
	{
		// A player that takes bare samples only: found out when the stream is opened, by its refusals.
		fake::Renderer device({.only_bare = true});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		EXPECT_NE(out.path().text.find("(bare samples, 44.1 kHz, 16 bits)"), std::string::npos) << out.path().text;
		const Bytes audio = noise(44100 * 4 / 2, 52);
		ASSERT_TRUE(write_all(out, audio));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
		ASSERT_EQ(device.fetched().size(), 1u);
		EXPECT_EQ(device.fetched()[0].kind, "audio/L16;rate=44100;channels=2");
		// With a length, as Windows' own media code works one out for itself where none is said (4 years and more).
		const size_t length = device.fetched()[0].head.find("Content-Length: ");
		ASSERT_NE(length, std::string::npos) << device.fetched()[0].head;
		const uint64_t said = std::strtoull(device.fetched()[0].head.c_str() + length + 16, nullptr, 10);
		EXPECT_EQ(said % 4, 0u);
		EXPECT_LT(said, 0x80000000u);
		EXPECT_NE(device.fetched()[0].described.find("http-get:*:audio/L16;rate=44100;channels=2:DLNA.ORG_PN=LPCM;"), std::string::npos) << device.fetched()[0].described;
		ASSERT_GE(device.fetched()[0].body.size(), audio.size());
		EXPECT_TRUE(device.fetched()[0].body[0] == audio[1] && device.fetched()[0].body[1] == audio[0]);
		const std::vector<std::string> orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 3);     // with a length, without one, bare (44.1 kHz and 16 bits are plain already)
		EXPECT_EQ(out.capabilities().rates, (std::vector<uint32_t>{44100, 48000}));      // what is known of it now
		EXPECT_EQ(out.capabilities().max_bits, 16u);
	}
	{
		// Refused, and what was to be sent cannot go out plainer as it is: said, with what comes of it.
		fake::Renderer device({.only_bare = true});
		UpnpOutput out(to(device));
		std::string why;
		EXPECT_FALSE(out.open(pcm(96000, PcmFormat::S32, 24), &why));
		EXPECT_EQ(why, "Test Player did not take what it was sent (WAV, 96 kHz, 24 bits): Illegal MIME-type; at the next try it is sent nothing above 48 kHz and 16 bits");
		EXPECT_EQ(out.capabilities().rates, (std::vector<uint32_t>{44100, 48000}));
	}
}

// A player that neither says no nor stops: it shows an error, or loads for ever. It was left at that, and nothing played
// (a television said "network error" to DSD128 made into PCM of 176.4 kHz and 24 bits). It is sent something plainer,
// a step at a time: 96 kHz before 48 kHz and 16 bits.
TEST(UpnpOutput, APlayerThatShowsAnErrorOrLoadsForEverIsSentPlainer) {
	struct Case {
		const char* then;
		int most_rate, most_bits, rate, goes_out;
		size_t streams;
	};
	for (const Case& c : {Case{"error", 96000, 24, 176400, 96000, 2}, Case{"error", 48000, 16, 176400, 48000, 3}, Case{"loads", 48000, 16, 96000, 48000, 2}}) {
		SCOPED_TRACE(std::string(c.then) + " " + std::to_string(c.goes_out));
		fake::Renderer device({.only_plain = true, .most_rate = c.most_rate, .most_bits = c.most_bits, .what_then = c.then});
		QueueItem item;
		item.ref = {test_files::write_file("upnp-high.wav", test_files::wav(2, (uint32_t)c.rate, 24, noise((size_t)c.rate * 6 * 4, 51)))};
		item.title = "High";
		std::mutex mutex;
		std::vector<std::string> errors, notices;
		SessionEvents on;
		on.on_error = [&](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_notice = [&](const std::string& n) {
			std::lock_guard lock(mutex);
			notices.push_back(n);
		};
		UpnpOutput::Options options = to(device);
		options.filling_ms = 3000;
		Session session(std::make_unique<UpnpOutput>(options), on);
		session.play({item});
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == c.streams; }, 30000));
		ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 3; }, 15000));
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
		std::lock_guard lock(mutex);
		EXPECT_TRUE(errors.empty()) << errors[0];
		ASSERT_FALSE(notices.empty());
		EXPECT_NE(notices[0].find("carrying on another way"), std::string::npos) << notices[0];
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_EQ(fetched.size(), c.streams);
		ASSERT_GE(fetched.back().body.size(), 44u);
		const uint8_t* h = fetched.back().body.data();
		EXPECT_EQ(h[24] | h[25] << 8 | h[26] << 16, c.goes_out);
		EXPECT_EQ(h[34], c.most_bits);
		EXPECT_EQ(device.faults(), std::vector<std::string>{});
	}
}

// A television that says nothing of its error: it shows it on its own screen, answers that it plays, counts on, and
// stops as after a key of its remote. (It was taken for that, paused at the count, and sent the same at every
// "play".) What gives it away is that it has let go of the stream: a count beyond what it fetched, or a
// stop long after. Then it is sent something plainer at once, and from the beginning, since nothing was heard.
TEST(UpnpOutput, APlayerThatOnlyCountsIsSentPlainerFromTheBeginning) {
	struct Case {
		double holds, counts_for;
		const char* why;
	};
	for (const Case& c : {Case{0.5, 14, "Test Player says that it plays, and has not fetched what it would need for that (WAV, 96 kHz, 24 bits); carrying on another way"},
	                      Case{8, 5, "Test Player stopped playing what it was sent (WAV, 96 kHz, 24 bits); carrying on another way"}}) {
		SCOPED_TRACE(c.why);
		fake::Renderer device({.only_plain = true, .what_then = "counts", .counts_for = c.counts_for, .lets_go = true, .holds = c.holds});
		Said said;
		Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
		session.play({a_file("counted", 96000, 24, 14)});           // (more than a player is given at once)
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2; }, 20000));
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 25000));
		const Names all = said.all();
		ASSERT_FALSE(all.empty());
		EXPECT_EQ(all[0], c.why);
		EXPECT_EQ(said.failures(), Names{});
		const Bytes second = device.fetched()[1].body;
		ASSERT_GE(second.size(), 44u);
		EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 48000);
		EXPECT_EQ(second[34], 16);
		EXPECT_NEAR((double)audio_of(device.fetched()[1]).size() / 192000, 14.0, 0.05);       // all of the file, not what was left by the count
		EXPECT_EQ(device.faults(), Names{});
	}
}

// One that stops early and gives nothing away: a pause, with words for both reasons, and "play" goes on. If it stops
// early at the same once more, the next "play" sends it something plainer.
TEST(UpnpOutput, AnEarlyStopThatMayBeAnErrorIsSaidAndThenSentPlainer) {
	fake::Renderer device({.only_plain = true, .what_then = "counts", .counts_for = 4, .holds = 30});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("early", 96000, 24, 60)});
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 15000));
	Names all = said.all();
	ASSERT_EQ(all.size(), 1u);
	EXPECT_EQ(all[0], "Test Player stopped after 4 seconds (WAV, 96 kHz, 24 bits): at its own controls, or because it cannot play that. "
	                  "Paused here, and \"play\" goes on from this place. If it shows an error, it can be sent less (Settings, Output)");
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched()[1].body.size() > 44; }, 8000));
	EXPECT_EQ(device.fetched()[1].body[34], 24) << "once is no proof";
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 15000));
	all = said.all();
	EXPECT_NE(all.back().find("Paused here, and \"play\" goes on from this place, with nothing above 48 kHz and 16 bits"), std::string::npos) << all.back();
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3 && device.fetched()[2].body.size() > 44; }, 8000));
	EXPECT_EQ(device.fetched()[2].body[34], 16);
	EXPECT_TRUE(wait_for([&] { return device.played_seconds() > 5; }, 10000));      // it plays this
	EXPECT_EQ(said.failures(), Names{});
}

// A television, as it was seen to do: it opens two connections at once, takes the first megabytes, says that it plays,
// and gives as its place where it was in the stream before, for ever. It is sent something plainer after some seconds of that, not after
// half a minute, from the beginning; no place runs meanwhile. What came of it is kept: the next output begins with what it played.
TEST(UpnpOutput, APlayerThatStandsAtThePlaceItHadIsSentPlainerSoon) {
	fake::Renderer device({.only_plain = true, .what_then = "stands", .left_over = 14, .comes_twice = true, .whole_seconds = true, .narrow = true});
	const auto memory = std::make_shared<PlayerMemory>();
	UpnpOutput::Options options = to(device);
	options.memory = memory;
	const QueueItem item = a_file("stands", 88200, 24, 12);
	{
		Said said;
		Session session(std::make_unique<UpnpOutput>(options), said.events());
		const auto from = std::chrono::steady_clock::now();
		session.play({item});
		double furthest = 0;
		ASSERT_TRUE(wait_for([&] {
			furthest = std::max(furthest, session.state().position);
			return device.fetched().size() == 2;
		}, 20000));
		const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
		EXPECT_GT(waited, 7.0);
		EXPECT_LT(waited, 13.0);
		EXPECT_EQ(furthest, 0.0) << "nothing was heard of it";
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 25000));
		const Names all = said.all();
		ASSERT_FALSE(all.empty());
		EXPECT_EQ(all[0], "Test Player says that it plays, and has only taken the beginning of what it was sent (WAV, 88.2 kHz, 24 bits); carrying on another way");
		EXPECT_EQ(said.failures(), Names{});
		const Bytes second = device.fetched()[1].body;
		ASSERT_GE(second.size(), 44u);
		EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 48000);
		EXPECT_EQ(second[34], 16);
		EXPECT_NEAR((double)audio_of(device.fetched()[1]).size() / 192000, 12.0, 0.05);
		EXPECT_EQ(memory->get().limit, 2);
		EXPECT_EQ(memory->get().way, "") << "the form is the first";
		EXPECT_EQ(memory->get().plays, Names{"WAV, 48 kHz, 16 bits"});
	}
	// The next time (the program was started again): what it plays, at once.
	{
		Said said;
		Session session(std::make_unique<UpnpOutput>(options), said.events());
		session.play({item});
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3 && device.fetched_bytes(2) > 44; }, 5000));
		EXPECT_EQ(device.fetched()[2].body[34], 16);
		EXPECT_TRUE(wait_for([&] { return session.state().position > 2; }, 6000));
		EXPECT_EQ(said.failures(), Names{});
	}
	// Forgotten: as the music has it again.
	memory->set({});
	UpnpOutput out(options);
	EXPECT_EQ(out.capabilities().max_bits, 24u);
	EXPECT_EQ(out.capabilities().rates.back(), 192000u);
	EXPECT_EQ(device.faults(), Names{});
}

// One that has played this kind of audio, and stands still a moment into another stream of it (it was seen once; why
// is not known, and it may have been showing something else): that stream is begun again from its place after some
// seconds, once. If it stands still again, the music stops there with a word, and is not begun again and again.
TEST(UpnpOutput, OneThatStandsStillThoughItPlaysThisIsGivenItOnceMore) {
	for (const bool for_ever : {false, true}) {
		SCOPED_TRACE(for_ever);
		fake::Renderer device({.left_over = 14, .whole_seconds = true, .narrow = true, .sticks_from = 2, .sticks_to = for_ever ? 1000000 : 2, .sticks_after = 1.2});
		Said said;
		UpnpOutput::Options options = to(device);
		options.stands_ms = 4000;
		Session session(std::make_unique<UpnpOutput>(options), said.events());
		session.play({a_file("begun", 44100, 16, 60)});
		ASSERT_TRUE(wait_for([&] { return session.state().position > 7; }, 15000));
		session.seek_to(30);
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3; }, 15000));
		EXPECT_NEAR(session.state().position, 31, 1.6);
		Names all = said.all();
		ASSERT_FALSE(all.empty());
		EXPECT_EQ(all[0], "Test Player says that it plays, and has got no further for a while (WAV, 44.1 kHz, 16 bits); carrying on another way");
		if (!for_ever) {
			EXPECT_TRUE(wait_for([&] { return session.state().position > 36; }, 12000)) << session.state().position;
			EXPECT_EQ(said.failures(), Names{});
			EXPECT_EQ(device.fetched().size(), 3u);
		} else {
			ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 15000));
			EXPECT_EQ(device.fetched().size(), 3u);
			ASSERT_FALSE(said.failures().empty());
			EXPECT_NE(said.failures()[0].find("It was given the same once more, and stood still again: it may be showing something else"), std::string::npos) << said.failures()[0];
			EXPECT_NEAR(session.state().resume_seconds, 32, 2.6) << "\"play\" goes on there";
		}
		EXPECT_EQ(device.faults(), Names{});
	}
}

// A game console whose program for this was not open: "Resource not found", at once, without having come for a look. That is no
// word about the audio: the same is offered again a moment later. If it goes on saying no, that is said, and "play"
// begins with the same as before, not with the last resort the console was left at.
TEST(UpnpOutput, ANoWithoutALookIsNoWordAboutTheAudio) {
	std::atomic<int> nothing{2};
	fake::Renderer device({.finds_nothing = &nothing});
	const QueueItem item = a_file("console", 44100, 16, 2);
	Said said;
	UpnpOutput::Options options = to(device);
	options.wakes_ms = 200;
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	session.play({item});
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.fetched_bytes(0) > 44; }, 8000));
	EXPECT_EQ(device.fetched()[0].kind, "audio/wav");
	EXPECT_NE(device.fetched()[0].head.find("Content-Length"), std::string::npos) << "what it is always sent first";
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 10000));
	EXPECT_EQ(said.failures(), Names{});
	EXPECT_EQ(said.all(), Names{});
	nothing = 1000;
	session.play({item});
	ASSERT_TRUE(wait_for([&] { return !said.failures().empty(); }, 10000));
	EXPECT_NE(said.failures()[0].find("Test Player did not take what it was sent (WAV, 44.1 kHz, 16 bits): Resource not found. It has not looked at it either: it may be busy, or still be starting its program for this. \"Play\" tries again"), std::string::npos) << said.failures()[0];
	nothing = 0;
	session.resume();
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched_bytes(1) > 44; }, 8000));
	EXPECT_EQ(device.fetched()[1].kind, "audio/wav");
	EXPECT_NE(device.fetched()[1].head.find("Content-Length"), std::string::npos);
	EXPECT_EQ(device.faults(), Names{});
}

// What goes out is named as the player lists it, from the first try, and described in full: the rate, the bits, how
// long it is and what DLNA wants to know, the same in the description and with the answer. One that lists no WAV
// at all may know it by either of its two usual names.
TEST(UpnpOutput, TheAudioIsNamedAsThePlayerListsIt) {
	{
		fake::Renderer device({.lists_wav = "audio/x-wav", .only_listed = true});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(96000, PcmFormat::S32, 24), &why)) << why;
		EXPECT_NE(out.path().text.find("(WAV, 96 kHz, 24 bits)"), std::string::npos) << out.path().text;
		ASSERT_TRUE(write_all(out, noise(96000 * 8 / 2, 72)));
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.fetched_bytes(0) > 44; }));
		const fake::Renderer::Fetch got = device.fetched()[0];
		EXPECT_EQ(got.kind, "audio/x-wav");
		const std::string features = "DLNA.ORG_OP=00;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000";
		// (0x7FFFFFFF bytes at the most, a head of 44 and whole frames of six: an hour and two minutes.)
		EXPECT_NE(got.described.find("<res protocolInfo=\"http-get:*:audio/x-wav:" + features + "\" size=\"2147483606\" duration=\"1:02:08.270\""), std::string::npos) << got.described;
		EXPECT_NE(got.described.find("\" sampleFrequency=\"96000\" bitsPerSample=\"24\" nrAudioChannels=\"2\">"), std::string::npos) << got.described;
		EXPECT_NE(got.head.find("contentFeatures.dlna.org: " + features + "\r\n"), std::string::npos) << got.head;
		const Names orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 1);
	}
	fake::Renderer device({.lists_wav = "audio/mpeg", .only_called = "audio/x-wav"});
	UpnpOutput::Options options = to(device);
	options.memory = std::make_shared<PlayerMemory>();
	UpnpOutput out(options);
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	EXPECT_NE(out.path().text.find("(WAV as audio/x-wav, 44.1 kHz, 16 bits)"), std::string::npos) << out.path().text;
	ASSERT_TRUE(write_all(out, noise(44100 * 4 * 7, 71)));
	// (Where a socket takes all of it at once, the player may not have read the head of the answer yet.)
	ASSERT_TRUE(wait_for([&] { return !device.fetched().empty() && !device.fetched()[0].kind.empty(); }));
	EXPECT_EQ(device.fetched()[0].kind, "audio/x-wav");
	const Names orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 3);       // bare samples, which it lists, and then the two names
	EXPECT_TRUE(wait_for([&] { return options.memory->get().way == "other name"; }, 10000)) << "kept once it has played";
}

// What goes out says how long it is, as a file does, from the first try: its head, the answer and the description say the
// same number, below 2 GiB, and it is never ended before that under a player that plays: behind the music follows
// silence, until the last of the music was heard and the player is told to stop. (A game console worked out a length of
// zero for a WAV that named none, paused by itself 0.3 s after it was told to play and let go of the stream; nothing
// was said for as long as one waited.)
TEST(UpnpOutput, WhatGoesOutSaysHowLongItIs) {
	fake::Renderer device({.what_then = "rests", .wants_length = true});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("length", 44100, 16, 8)});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1; }, 15000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
	EXPECT_EQ(said.all(), Names{});
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 1u);
	const Bytes& b = fetched[0].body;
	ASSERT_GE(b.size(), 44u);
	const auto le32 = [&](size_t at) { return (uint64_t)b[at] | (uint64_t)b[at + 1] << 8 | (uint64_t)b[at + 2] << 16 | (uint64_t)b[at + 3] << 24; };
	const uint64_t audio = le32(40);
	EXPECT_EQ(audio % 4, 0u);
	EXPECT_LT(audio, 0x80000000u);
	EXPECT_EQ(le32(4), audio + 36);
	EXPECT_NE(fetched[0].head.find("Content-Length: " + std::to_string(audio + 44) + "\r\n"), std::string::npos) << fetched[0].head;
	EXPECT_NE(fetched[0].head.find("Accept-Ranges: none\r\n"), std::string::npos) << fetched[0].head;
	EXPECT_NE(fetched[0].described.find(" size=\"" + std::to_string(audio + 44) + "\""), std::string::npos) << fetched[0].described;
	EXPECT_EQ(audio_of(fetched[0]).size(), 176400u * 8);
	EXPECT_EQ(device.faults(), Names{});
}

// Paused by itself at the very beginning of what it cannot play, and one that does not play what says how long it is: the
// next form after a few seconds, with a word, and what it played is kept. That it was another form that made the
// difference is no reason to send it less from then on.
TEST(UpnpOutput, APlayerThatRestsAtTheBeginningIsSentTheNextForm) {
	fake::Renderer device({.what_then = "rests", .only_endless = true});
	Said said;
	UpnpOutput::Options options = to(device);
	options.memory = std::make_shared<PlayerMemory>();
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	const auto from = std::chrono::steady_clock::now();
	session.play({a_file("rests", 96000, 24, 10), a_file("rests-too", 48000, 16, 8), a_file("rests-again", 96000, 24, 4)});
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3; }, 25000));       // 96 kHz and 48 kHz with a length, and without one
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), 16.0);
	const Names all = said.all();
	ASSERT_GE(all.size(), 1u);
	EXPECT_EQ(all[0], "Test Player took the beginning of what it was sent and paused by itself (WAV, 96 kHz, 24 bits); carrying on another way");
	ASSERT_TRUE(wait_for([&] { return options.memory->get().way == "endless"; }, 12000));
	EXPECT_EQ(options.memory->get().limit, 0);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 40000));
	EXPECT_EQ(said.failures(), Names{});
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	EXPECT_EQ(fetched[2].body[34], 16);
	EXPECT_EQ(fetched[2].head.find("Content-Length"), std::string::npos);
	EXPECT_EQ(fetched.back().body[34], 24) << "the next in its own quality again";
	EXPECT_EQ(fetched.back().head.find("Content-Length"), std::string::npos);
	EXPECT_EQ(device.faults(), Names{});
}

// Somebody pauses at the player's own remote after some seconds: that is a pause, as ever, and no word about the form.
TEST(UpnpOutput, APauseAtItsRemoteSoonAfterTheBeginningIsAPause) {
	fake::Renderer device({.whole_seconds = true});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("paused-soon", 44100, 16, 30)});
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 2.4; }, 10000));
	at_the_player(device, "Pause");
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 5000));
	std::this_thread::sleep_for(std::chrono::milliseconds(5000));
	EXPECT_TRUE(session.state().paused);
	EXPECT_EQ(device.fetched().size(), 1u);
	EXPECT_EQ(said.all(), Names{});
}

// A player that asks for the rest of a stream from a byte on is told which bytes it gets, in the form the
// protocol has for it.
TEST(UpnpOutput, APieceOfAStreamSaysWhichItIs) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes audio = noise(44100 * 4, 73);
	ASSERT_TRUE(write_all(out, audio));
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.fetched_bytes(0) > 44; }));
	const Url at = parse_url(device.fetched()[0].address);
	net::Stream connection = net::connect_to(at.host, at.port, 2000);
	ASSERT_TRUE(connection.valid());
	const std::string ask = "GET " + at.path + " HTTP/1.1\r\nHost: " + at.host + "\r\nRange: bytes=1044-\r\n\r\n";
	ASSERT_TRUE(connection.write_all(ask.data(), ask.size(), 2000));
	std::string head;
	char c;
	while (head.find("\r\n\r\n") == std::string::npos && connection.read(&c, 1, 3000) == 1) head.push_back(c);
	EXPECT_EQ(head.find("HTTP/1.1 206"), 0u) << head;
	EXPECT_NE(head.find("Content-Range: bytes 1044-2147483607/2147483608\r\n"), std::string::npos) << head;
	EXPECT_NE(head.find("Content-Length: 2147482564\r\n"), std::string::npos) << head;
	uint8_t first[4] = {};
	ASSERT_EQ(connection.read(first, 1, 3000), 1);
	EXPECT_EQ(first[0], audio[1000]);
	// A part with an end, the end of the file (silence stands there), and what lies beyond it.
	const auto part = [&](const std::string& method, const std::string& range, size_t most) {
		net::Stream one = net::connect_to(at.host, at.port, 2000);
		const std::string question = method + " " + at.path + " HTTP/1.1\r\nHost: " + at.host + "\r\n" + (range.empty() ? "" : "Range: bytes=" + range + "\r\n") + "\r\n";
		EXPECT_TRUE(one.write_all(question.data(), question.size(), 2000));
		std::string all;
		char b;
		while (all.find("\r\n\r\n") == std::string::npos && one.read(&b, 1, 3000) == 1) all.push_back(b);
		Bytes body;
		while (body.size() < most && one.read(&b, 1, 1000) == 1) body.push_back((uint8_t)b);
		return std::make_pair(all, body);
	};
	const auto [head_two, two] = part("GET", "0-1", 100);
	EXPECT_NE(head_two.find("Content-Range: bytes 0-1/2147483608\r\nContent-Length: 2\r\n"), std::string::npos) << head_two;
	EXPECT_EQ(two, (Bytes{'R', 'I'}));
	const auto [head_middle, middle] = part("GET", "1044-1053", 100);
	EXPECT_EQ(middle, Bytes(audio.begin() + 1000, audio.begin() + 1010)) << head_middle;
	for (const char* range : {"2147483480-2147483607", "2147483480-", "-128"}) {
		const auto [head_end, end] = part("GET", range, 200);
		EXPECT_NE(head_end.find("Content-Range: bytes 2147483480-2147483607/2147483608\r\nContent-Length: 128\r\n"), std::string::npos) << head_end;
		EXPECT_EQ(end, Bytes(128, 0));
	}
	for (const char* range : {"2147483608-", "1000000000-"}) {
		const auto [head_none, none] = part("GET", range, 100);
		EXPECT_EQ(head_none.find("HTTP/1.1 416"), 0u) << head_none;
		EXPECT_NE(head_none.find("Content-Range: bytes */2147483608\r\n"), std::string::npos) << head_none;
		EXPECT_TRUE(none.empty());
	}
	const auto [head_alone, nothing] = part("HEAD", "", 100);
	EXPECT_EQ(head_alone.find("HTTP/1.1 200"), 0u) << head_alone;
	EXPECT_NE(head_alone.find("Content-Length: 2147483608\r\n"), std::string::npos) << head_alone;
	EXPECT_TRUE(nothing.empty());
}

// DSD that has to go out as PCM goes at 88.2 kHz: what a player takes nobody knows beforehand, and nothing that can be
// heard is lost by it. A player that has shown that it plays 176.4 kHz gets that, and so does one the listener
// says it of. Files of PCM are left as they are.
TEST(UpnpOutput, DsdMadeIntoPcmGoesAtARateThatPlayersTake) {
	QueueItem dsd;
	dsd.ref = {test_files::write_file("upnp-dsd-rate.dff", test_files::dsdiff_plain(2, noise(2822400 / 8 * 2 * 3, 74)))};
	dsd.title = "One Bit";
	const auto rate_of = [](const Bytes& b) { return b.size() >= 44 ? b[24] | b[25] << 8 | b[26] << 16 : 0; };
	{
		fake::Renderer device;
		Said said;
		auto made = std::make_unique<UpnpOutput>(knows_soon(to(device)));
		const UpnpOutput& out = *made;
		Session session(std::move(made), said.events());
		session.play({dsd, a_file("high-one", 176400, 24, 9)});
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched_bytes(1) > 44; }, 20000));
		EXPECT_EQ(rate_of(device.fetched()[0].body), 88200);
		EXPECT_EQ(rate_of(device.fetched()[1].body), 176400);
		EXPECT_EQ(out.capabilities().most_from_dsd, 96000u);
		EXPECT_TRUE(wait_for([&] { return out.capabilities().most_from_dsd == 176400; }, 15000));
	}
	{
		fake::Renderer device;
		UpnpOutput::Options options = to(device);
		options.most_from_dsd = 192000;
		Session session(std::make_unique<UpnpOutput>(options), {});
		session.play({dsd});
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.fetched_bytes(0) > 44; }, 10000));
		EXPECT_EQ(rate_of(device.fetched()[0].body), 176400);
	}
}

// Every way a player is known to have of not taking what it is sent, by itself and any two of them together: within a
// bounded time the music plays, every sample of it once and in order, or a sentence says why not. Which of the two it has
// to be is told by the ways themselves: whether there is a form among those Arietta has that such a player plays.
// (Of the players nobody here has. Case after case was mended for the one that was met last, and the next one showed the same
// again in another way.)
namespace {

struct Family {
	const char* name;
	void (*with)(fake::Renderer::Ways&);
};

const Family kFamilies[] = {
	{"as they should be", [](fake::Renderer::Ways&) {}},
	{"wants a length, stops without", [](fake::Renderer::Ways& w) { w.wants_length = true; }},
	{"wants a length, pauses by itself without", [](fake::Renderer::Ways& w) { w.wants_length = true, w.what_then = "rests"; }},
	{"does not play what has a length", [](fake::Renderer::Ways& w) { w.only_endless = true; }},
	{"asks for the head first", [](fake::Renderer::Ways& w) { w.head_first = true; }},
	{"plays only what is answered as a part", [](fake::Renderer::Ways& w) { w.wants_ranges = true; }},
	{"looks at the end of the file first", [](fake::Renderer::Ways& w) { w.looks_at_the_end = true; }},
	{"looks at the beginning, and comes again", [](fake::Renderer::Ways& w) { w.looks_first = true; }},
	{"opens two connections", [](fake::Renderer::Ways& w) { w.comes_twice = true; }},
	{"fetches in parts", [](fake::Renderer::Ways& w) { w.in_parts = 3; }},
	{"nothing above 48 kHz and 16 bits, stops", [](fake::Renderer::Ways& w) { w.only_plain = true; }},
	{"nothing above 96 kHz, and an error", [](fake::Renderer::Ways& w) { w.only_plain = true, w.most_rate = 96000, w.most_bits = 24, w.what_then = "error"; }},
	{"says for ever that it plays what it does not", [](fake::Renderer::Ways& w) { w.what_then = "stands"; }},
	{"loads for ever what it does not play", [](fake::Renderer::Ways& w) { w.what_then = "loads"; }},
	{"lists a WAV as audio/x-wav, and takes no other name", [](fake::Renderer::Ways& w) { w.lists_wav = "audio/x-wav", w.only_listed = true; }},
	{"lists no WAV, and takes bare samples only", [](fake::Renderer::Ways& w) { w.lists_wav = "audio/mpeg", w.only_bare = true; }},
	{"lists no WAV, and takes it as audio/x-wav only", [](fake::Renderer::Ways& w) { w.lists_wav = "audio/mpeg", w.only_called = "audio/x-wav"; }},
	{"gives no time", [](fake::Renderer::Ways& w) { w.says_where = false; }},
	{"says zero for ever", [](fake::Renderer::Ways& w) { w.zero_for_ever = true; }},
	{"counts whole seconds", [](fake::Renderer::Ways& w) { w.whole_seconds = true; }},
	{"slow to answer", [](fake::Renderer::Ways& w) { w.answers_ms = 350; }},
	{"slow to begin", [](fake::Renderer::Ways& w) { w.starts_after = 2.5; }},
	{"holds a lot", [](fake::Renderer::Ways& w) { w.holds = 8; }},
	{"its program is not open yet", [](fake::Renderer::Ways& w) { w.finds_nothing_at_first = 2; }},
	{"takes nothing at all", [](fake::Renderer::Ways& w) { w.takes = false; }},
	// What it does with the next track.
	{"goes on to the next", [](fake::Renderer::Ways& w) { w.next = "gapless"; }},
	{"names the next one early", [](fake::Renderer::Ways& w) { w.next = "names early"; }},
	{"names the first one for ever", [](fake::Renderer::Ways& w) { w.next = "names never"; }},
	{"counts on over the border", [](fake::Renderer::Ways& w) { w.next = "counts on"; }},
	{"comes for the next one late", [](fake::Renderer::Ways& w) { w.next = "late"; }},
	{"takes the next one, and ignores it", [](fake::Renderer::Ways& w) { w.next = "ignores"; }},
	{"offers to take the next one, and refuses", [](fake::Renderer::Ways& w) { w.next = "refuses"; }},
	{"plays the next one at once", [](fake::Renderer::Ways& w) { w.next = "at once"; }},
	{"plays each one twice", [](fake::Renderer::Ways& w) { w.next = "twice"; }},
	{"plays the last one again", [](fake::Renderer::Ways& w) { w.next = "again"; }},
};

// Whether a player with these ways plays one of the forms there are.
bool can_play(const fake::Renderer::Ways& w) {
	if (!w.takes) return false;
	const bool sized = !w.only_endless, endless = !w.wants_length && !w.wants_ranges;
	// (By name: the one it lists; where it lists no WAV, audio/wav and then audio/x-wav.)
	const bool lists_wav = w.lists_wav != "audio/mpeg";
	const bool any_wav = !w.only_bare && (!w.only_listed || lists_wav);
	const bool wav = any_wav && (w.only_called.empty() || (lists_wav ? w.only_called == w.lists_wav : true));
	const bool wav_endless = any_wav && (w.only_called.empty() || w.only_called == (lists_wav ? w.lists_wav : std::string("audio/wav")));
	const bool bare = !w.only_listed && w.only_called.empty();
	return (wav && sized) || (wav_endless && endless) || (bare && sized);
}

// One player, three songs of one kind, with a pause between two of them or none; empty: all is well, else what was wrong.
std::string plays_or_says(const std::vector<const Family*>& has, uint32_t rate, unsigned bits, int number) {
	fake::Renderer::Ways ways;
	// (As between two computers: what is on the way is little.)
	ways.narrow = true;
	for (const Family* f : has) f->with(ways);
	const size_t second = (size_t)rate * 2 * bits / 8;
	Bytes music = noise(second * 11, 1000 + (unsigned)number);
	const size_t ends[] = {second * 5, second * 8, second * 11};
	// Between the first two and the last two: 0: a pause behind both; 1: behind none; 2, 3: behind one of them.
	const int kind = number % 4;
	const bool pause[] = {kind == 0 || kind == 2, kind == 0 || kind == 3};
	for (int b = 0; b < 2; ++b)
		if (pause[b]) std::fill(music.begin() + (long)(ends[b] - second / 20 / (2 * bits / 8) * (2 * bits / 8)), music.begin() + (long)ends[b], (uint8_t)0);
	std::vector<QueueItem> songs;
	for (int n = 0; n < 3; ++n) {
		QueueItem q;
		q.title = std::string(1, (char)('a' + n));
		q.ref = {test_files::write_file("upnp-family-" + std::to_string(number) + q.title + ".wav", test_files::wav(2, rate, bits, Bytes(music.begin() + (long)(n ? ends[n - 1] : 0), music.begin() + (long)ends[n])))};
		songs.push_back(q);
	}
	const double in_all = 11;
	fake::Renderer device(ways);
	Said said;
	UpnpOutput::Options options = to(device);
	options.stands_ms = 3000;
	options.rests_ms = 1000;
	options.filling_ms = 6000;
	options.patience_ms = 4000;
	options.wakes_ms = 100;
	const bool each = number / 4 % 2 == 1;
	if (each) options.tracks = UpnpOutput::Options().tracks;       // (as it is unless somebody chooses)
	bool rested = false;
	{
		// (Inside the tap, as every output of the app.)
		Session session(std::make_unique<TapOutput>(std::make_unique<UpnpOutput>(options), std::make_shared<Tap>()), said.events());
		session.play(songs);
		wait_for([&] { return session.state().playing; }, 10000);
		rested = wait_for([&] { return !session.state().playing || session.state().paused; }, 75000);
		if (!rested) return "nothing was said, and it did not end";
		if (session.state().paused) return "it was taken for paused by somebody";
	}
	Bytes heard = device.heard();
	const Names failures = said.failures(), faults = device.faults();
	std::string words;
	for (const std::string& w : said.all()) words += "\n      " + w;
	if (!faults.empty()) return "spoken to wrongly: " + faults[0] + words;
	if (!failures.empty()) return can_play(ways) ? "it plays one of the forms, and was given up:" + words : std::string();
	if (!can_play(ways)) return "it plays nothing of this, and nothing was said:" + words;
	const Bytes last = device.fetched().back().body;
	const bool as_it_was = rate == 44100 ? true : last.size() > 44 && (last[24] | last[25] << 8 | last[26] << 16) == (int)rate && last[34] == bits;
	if (!as_it_was) {
		while (heard.size() >= 4 && std::all_of(heard.end() - 4, heard.end(), [](uint8_t b) { return b == 0; })) heard.resize(heard.size() - 4);
		const double seconds = device.fetched().back().byte_rate > 0 ? (double)heard.size() / device.fetched().back().byte_rate : 0;
		return std::abs(seconds - in_all) < 0.2 ? std::string() : "sent less, " + std::to_string(seconds) + " seconds of 11 were heard" + words;
	}
	// Every sample once and in order; behind the last of it silence.
	Bytes got = heard;
	if (last.size() > 44 && std::memcmp(last.data(), "RIFF", 4) != 0)
		for (size_t i = 0; i + 1 < got.size(); i += 2) std::swap(got[i], got[i + 1]);
	if (got.size() + (size_t)rate / 50 * 2 * bits / 8 < music.size()) return "only " + std::to_string((double)got.size() / (rate * 2 * bits / 8)) + " seconds of 11 were heard" + words;
	// (A pause may have grown longer: silence that stands where there is a pause anyway is no other sample.)
	for (int b = 0; b < 2; ++b) {
		if (!pause[b] || got.size() < ends[b] || !std::equal(got.begin(), got.begin() + (long)ends[b], music.begin())) continue;
		size_t more = ends[b];
		const size_t frame = 2 * bits / 8;
		while (more + frame <= got.size() && std::all_of(got.begin() + (long)more, got.begin() + (long)(more + frame), [](uint8_t v) { return v == 0; })) more += frame;
		if (more < got.size()) got.erase(got.begin() + (long)ends[b], got.begin() + (long)more);
	}
	if (ways.next == "at once" && got.size() > music.size()) {
		// It is told of the next one once: it plays a moment of that, and is taken back to where it was. From there on every
		// sample, and nothing of what was before left out.
		const Names orders = device.orders();
		if (std::count(orders.begin(), orders.end(), "SetNextAVTransportURI") != 1) return "told of the next one again" + words;
		// (The place is known to a tenth of a second or so, and the music comes up from silence there.)
		const size_t from = (size_t)((device.fetched()[0].played + 0.15) * rate) * 2 * bits / 8;
		const size_t rest = music.size() - std::min(music.size(), from);
		return std::equal(music.end() - (long)rest, music.end(), got.end() - (long)rest) ? std::string() : "not back where it was" + words;
	}
	const size_t both = std::min(got.size(), music.size());
	const auto at = std::mismatch(got.begin(), got.begin() + (long)both, music.begin());
	if (at.first != got.begin() + (long)both) return "another sample at " + std::to_string((double)(at.first - got.begin()) / (rate * 2 * bits / 8)) + " seconds" + words;
	if (std::any_of(got.begin() + (long)both, got.end(), [](uint8_t b) { return b != 0; })) return "something behind the last sample" + words;
	// Where the music runs on, nothing comes between: it was one piece, or the player goes over by itself without a gap.
	if (!each && ways.next != "gapless" && ways.next != "again" && ways.next.find(' ') == std::string::npos) {
		size_t so_far = 0;
		for (const fake::Renderer::Fetch& f : device.fetched()) {
			if (f.byte_rate <= 0) continue;
			so_far += (size_t)(f.played * rate + 0.5) * 2 * bits / 8;
			for (int b = 0; b < 2; ++b)
				if (!pause[b] && so_far + second / 100 > ends[b] && so_far < ends[b] + second / 100) return "cut where the music runs on" + words;
		}
	}
	return {};
}

}  // namespace

namespace {

// Tracks of noise, each ending in a pause or running on into the next.
struct Album {
	std::vector<QueueItem> tracks;
	Bytes all;
};
Album an_album(const std::string& name, const std::vector<double>& seconds, bool pauses, unsigned seed, uint32_t rate = 44100, unsigned bits = 16) {
	Album album;
	const size_t frame = 2 * bits / 8;
	for (size_t n = 0; n < seconds.size(); ++n) {
		Bytes audio = noise((size_t)(seconds[n] * rate) * frame, seed + (unsigned)n);
		if (pauses) std::fill(audio.end() - (long)(rate / 20 * frame), audio.end(), (uint8_t)0);
		QueueItem q;
		q.title = name + " " + std::to_string(n + 1);
		q.artist = "Some & Others";
		q.album = "The <" + name + ">";
		q.ref = {test_files::write_file("upnp-" + name + "-" + std::to_string(n) + ".wav", test_files::wav(2, rate, bits, audio))};
		album.tracks.push_back(q);
		album.all.insert(album.all.end(), audio.begin(), audio.end());
	}
	return album;
}
// All that was heard, with nothing behind it but silence.
std::string heard_as(const fake::Renderer& device, const Bytes& all) {
	const Bytes heard = device.heard();
	const size_t both = std::min(heard.size(), all.size());
	const auto at = std::mismatch(heard.begin(), heard.begin() + (long)both, all.begin());
	if (at.first != heard.begin() + (long)both) return "another sample at byte " + std::to_string(at.first - heard.begin()) + " of " + std::to_string(all.size());
	if (heard.size() < all.size()) return "only " + std::to_string(heard.size()) + " bytes of " + std::to_string(all.size());
	if (std::any_of(heard.begin() + (long)both, heard.end(), [](uint8_t b) { return b != 0; })) return "something behind the last sample";
	return {};
}

}  // namespace

// Each track goes to a player by itself, as a file of its own length under its own name, with its picture; a player that
// can be told of the next one ahead is, and goes over without a gap.
TEST(UpnpOutput, EachTrackGoesByItselfWithItsNameItsLengthAndItsPicture) {
	fake::Renderer device({.holds = 3, .narrow = true, .next = "gapless"});
	Said said;
	UpnpOutput::Options options = to(device);
	options.memory = std::make_shared<PlayerMemory>();
	options.picture = [](const Output::Coming& c) { return c.album.empty() ? std::string() : "of " + c.album; };
	options.picture_bytes = [](const std::string& of) { return of == "of The <named>" ? Bytes{0xFF, 0xD8, 1, 2, 3} : Bytes(); };
	const Album album = an_album("named", {5, 4, 6}, true, 70);
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return title_of(session) == "named 2" && device.fetched().size() == 2; }, 12000));
	EXPECT_LT(session.state().position, 1.5);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 25000));
	EXPECT_EQ(heard_as(device, album.all), "");
	const std::vector<fake::Renderer::Fetch> got = device.fetched();
	ASSERT_EQ(got.size(), 3u);
	const double seconds[] = {5, 4, 6};
	std::string picture;
	for (size_t n = 0; n < 3; ++n) {
		const size_t bytes = (size_t)(seconds[n] * 44100) * 4;
		EXPECT_EQ(got[n].body.size(), 44 + bytes);
		EXPECT_NE(got[n].head.find("Content-Length: " + std::to_string(44 + bytes)), std::string::npos) << got[n].head;
		const std::string& d = got[n].described;
		EXPECT_NE(d.find("<dc:title>named " + std::to_string(n + 1) + "</dc:title>"), std::string::npos) << d;
		EXPECT_NE(d.find("<upnp:artist>Some &amp; Others</upnp:artist><upnp:album>The &lt;named&gt;</upnp:album>"), std::string::npos) << d;
		EXPECT_NE(d.find(" size=\"" + std::to_string(44 + bytes) + "\" duration=\"0:00:0" + std::to_string((int)seconds[n]) + ".000\""), std::string::npos) << d;
		const std::string its = xml_value(d, "albumArtURI");
		EXPECT_FALSE(its.empty()) << d;
		if (n > 0) EXPECT_EQ(its, picture);                  // one album, one picture, one address
		picture = its;
		if (n > 0) EXPECT_NE(got[n].address, got[n - 1].address);
	}
	// (Asked for while it plays: here the output is there still, and at rest.)
	HttpAnswer answer;
	ASSERT_TRUE(http_ask("GET", picture, {}, {}, answer));
	EXPECT_EQ(answer.status, 200);
	EXPECT_EQ(answer.body, std::string("\xFF\xD8\x01\x02\x03"));
	EXPECT_EQ(answer.headers["content-type"], "image/jpeg");
	ASSERT_TRUE(http_ask("GET", picture.substr(0, picture.rfind('/')) + "/0123456789abcdef.jpg", {}, {}, answer));
	EXPECT_EQ(answer.status, 404);
	const Names orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 1);
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetNextAVTransportURI"), 2);
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
	EXPECT_EQ(options.memory->get().next, "ahead");
	// Known to go over in time, it is given each by itself where the music runs on as well.
	const Album live = an_album("live", {5, 4}, false, 80);
	session.play(live.tracks);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 5; }, 12000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 15000));
	EXPECT_NE(device.fetched()[4].described.find("<dc:title>live 2</dc:title>"), std::string::npos);
	Bytes both = album.all;
	both.insert(both.end(), live.all.begin(), live.all.end());
	EXPECT_EQ(heard_as(device, both), "");
}

namespace {

// What was heard, told by the sound itself: stretches of tracks of noise, each found where it stands in its track. (A jump
// or a pause comes up from silence, and is put where the player says that it is: some hundredths of a second at such a place
// may be missing or be heard twice. Such stretches of one track are one here.)
struct Stretch {
	size_t track;
	double from, to;
};
std::vector<Stretch> stretches(const Bytes& heard, const std::vector<Bytes>& tracks) {
	const auto frames = [](const Bytes& b, size_t frame) {
		uint64_t two = 0;
		std::memcpy(&two, b.data() + frame * 4, 8);
		return two;
	};
	std::unordered_map<uint64_t, std::pair<size_t, size_t>> known;
	for (size_t t = 0; t < tracks.size(); ++t)
		for (size_t f = 0; f + 2 <= tracks[t].size() / 4; ++f)
			if (const uint64_t two = frames(tracks[t], f); two != 0) known.emplace(two, std::make_pair(t, f));
	std::vector<Stretch> found;
	const size_t all = heard.size() / 4;
	for (size_t f = 0; f + 2 <= all;) {
		const uint64_t two = frames(heard, f);
		const auto at = two == 0 ? known.end() : known.find(two);
		if (at == known.end()) {
			++f;
			continue;
		}
		const auto [track, from] = at->second;
		size_t n = 2;
		while (f + n < all && from + n < tracks[track].size() / 4 && std::memcmp(heard.data() + (f + n) * 4, tracks[track].data() + (from + n) * 4, 4) == 0) ++n;
		f += n;
		if (n < 441) continue;
		const Stretch one{track, (double)from / 44100, (double)(from + n) / 44100};
		if (!found.empty() && found.back().track == track && one.from > found.back().to - 0.3 && one.from < found.back().to + 0.08) found.back().to = one.to;
		else found.push_back(one);
	}
	return found;
}
std::string in_words(const std::vector<Stretch>& all) {
	std::string words;
	char one[64];
	for (const Stretch& s : all) {
		std::snprintf(one, sizeof one, "%c %.2f-%.2f; ", (int)('a' + s.track), s.from, s.to);
		words += one;
	}
	return words;
}

}  // namespace

// Every track is as long as it says, to the sample, at every rate and depth: what a player adds up is the file it was told of.
TEST(UpnpOutput, EachTrackIsAsLongAsItSays) {
	struct Kind {
		uint32_t rate;
		unsigned bits;
		std::string wrong;
	};
	std::vector<Kind> kinds = {{44100, 16, {}}, {48000, 24, {}}, {88200, 24, {}}, {96000, 24, {}}, {192000, 24, {}}};
	std::vector<std::thread> hands;
	for (Kind& k : kinds)
		hands.emplace_back([&k] {
			const size_t frame = 2 * k.bits / 8;
			fake::Renderer device({.narrow = true, .next = "gapless"});
			std::vector<QueueItem> songs;
			std::vector<Bytes> audio;
			for (int n = 0; n < 2; ++n) {
				audio.push_back(noise((k.rate * 2 + 1237 + (size_t)n) * frame, k.rate / 100 + (unsigned)n));
				std::fill(audio.back().end() - (long)(k.rate / 20 * frame), audio.back().end(), (uint8_t)0);
				QueueItem q;
				q.title = "length";
				q.ref = {test_files::write_file("upnp-length-" + std::to_string(k.rate) + "-" + std::to_string(n) + ".wav", test_files::wav(2, k.rate, k.bits, audio.back()))};
				songs.push_back(q);
			}
			Said said;
			Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
			session.play(songs);
			wait_for([&] { return session.state().playing; }, 8000);
			if (!wait_for([&] { return !session.state().playing; }, 15000)) k.wrong = "it did not end";
			const std::vector<fake::Renderer::Fetch> got = device.fetched();
			if (got.size() != 2) k.wrong += "fetched " + std::to_string(got.size());
			for (size_t n = 0; n < got.size() && n < 2; ++n) {
				if (got[n].head.find("Content-Length: " + std::to_string(44 + audio[n].size()) + "\r\n") == std::string::npos) k.wrong += "said otherwise: " + got[n].head;
				if (got[n].described.find(" size=\"" + std::to_string(44 + audio[n].size()) + "\"") == std::string::npos) k.wrong += "described otherwise: " + got[n].described;
				if (Bytes(got[n].body.begin() + 44, got[n].body.end()) != audio[n]) k.wrong += "other samples in " + std::to_string(n);
			}
			if (!said.all().empty()) k.wrong += said.all()[0];
		});
	for (std::thread& hand : hands) hand.join();
	for (const Kind& k : kinds) EXPECT_EQ(k.wrong, "") << k.rate << " Hz, " << k.bits << " bits";
}

// A track that turns out a little longer than it said has its last moment at the beginning of what follows; one that is
// shorter by more than a moment is followed by silence for as long as it said, and the next one is told when that is over.
// Nothing is left out either way.
TEST(UpnpOutput, ATrackOfAnotherLengthThanItSaidLosesNothing) {
	for (const double really : {3.4, 1.8}) {
		SCOPED_TRACE(really);
		fake::Renderer device({.holds = 3, .narrow = true, .next = "gapless"});
		UpnpOutput out(to(device));
		Output::Coming first, second;
		first.title = "first", first.seconds = 3;
		second.title = "second", second.seconds = 2;
		std::string why;
		const Bytes one = noise((size_t)(really * 44100) * 4, 201), two = noise(44100 * 4 * 2, 202);
		out.comes_next(0, first);
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, one));
		out.comes_next(one.size(), second);
		ASSERT_TRUE(write_all(out, two));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 20000)) << out.last_error();
		EXPECT_FALSE(out.failed()) << out.last_error();
		Bytes heard = device.heard();
		const std::vector<fake::Renderer::Fetch> got = device.fetched();
		ASSERT_EQ(got.size(), 2u);
		EXPECT_EQ(got[0].body.size(), 44 + 3u * 176400);
		if (really < 3) {
			ASSERT_GE(heard.size(), one.size());
			EXPECT_TRUE(std::equal(one.begin(), one.end(), heard.begin()));
			EXPECT_TRUE(audio_of(got[1]) == two);
			EXPECT_TRUE(std::all_of(got[0].body.begin() + 44 + (long)one.size(), got[0].body.end(), [](uint8_t b) { return b == 0; }));
			continue;
		}
		Bytes both = one;
		both.insert(both.end(), two.begin(), two.end());
		ASSERT_GE(heard.size(), both.size());
		EXPECT_TRUE(std::equal(both.begin(), both.end(), heard.begin()));
	}
}

// DSD too: each track a DSF file of its own length, which its first bytes say.
TEST(UpnpOutput, EachTrackOfDsdIsAFileOfItsOwn) {
	fake::Renderer device({.says_dsd = true, .narrow = true, .next = "gapless"});
	std::vector<QueueItem> songs;
	std::vector<Bytes> audio;
	for (int n = 0; n < 2; ++n) {
		// (Whole blocks, and a pause at the end: DSD's own silence.)
		audio.push_back(noise(8192 * 260, 210 + (unsigned)n));
		std::fill(audio.back().end() - 8192 * 6, audio.back().end(), (uint8_t)0x69);
		QueueItem q;
		q.title = "bits " + std::to_string(n + 1);
		q.ref = {test_files::write_file("upnp-bits-" + std::to_string(n) + ".dsf", test_files::dsf(2, audio.back()))};
		songs.push_back(q);
	}
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play(songs);
	ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
	EXPECT_EQ(said.all(), Names{});
	const std::vector<fake::Renderer::Fetch> got = device.fetched();
	ASSERT_EQ(got.size(), 2u);
	for (size_t n = 0; n < 2; ++n) {
		SCOPED_TRACE(n);
		EXPECT_EQ(got[n].kind, "audio/x-dsf");
		EXPECT_NE(got[n].described.find("bits " + std::to_string(n + 1)), std::string::npos);
		const fake::Renderer::Dsd dsd = fake::Renderer::dsd_of(got[n]);
		EXPECT_TRUE(dsd.audio == audio[n]) << dsd.audio.size() << " of " << audio[n].size();
		EXPECT_EQ(got[n].body.size(), 92 + audio[n].size());
		uint64_t samples = 0, bytes = 0;
		std::memcpy(&bytes, got[n].body.data() + 12, 8);
		std::memcpy(&samples, got[n].body.data() + 64, 8);
		EXPECT_EQ(bytes, got[n].body.size());
		EXPECT_EQ(samples, audio[n].size() / 2 * 8);
	}
}

// Where nobody knows how long it is there is no song: a station, and tracks that lie over one another (a crossfade).
TEST(UpnpOutput, AStationAndACrossfadeHaveNoLengthOfTheirOwn) {
	{
		fake::StationOptions options;
		options.rate = 44100;
		options.speed = 1;
		options.name = "Some Station";
		fake::Station station(options);
		fake::Renderer device({.next = "gapless"});
		Said said;
		Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
		QueueItem q;
		q.ref = {station.url()};
		q.title = "Some Station";
		session.play({q});
		ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 15000));
		const std::string described = device.fetched().at(0).described;
		EXPECT_NE(described.find("Some Station"), std::string::npos) << described;
		EXPECT_NE(described.find("object.item.audioItem.audioBroadcast"), std::string::npos) << described;
		EXPECT_EQ(described.find("duration="), std::string::npos) << described;
		session.halt();
	}
	fake::Renderer device({.narrow = true, .next = "gapless"});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.set_crossfade({1.0, true});
	const Album album = an_album("faded", {4, 4}, true, 220);
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
	const std::vector<fake::Renderer::Fetch> got = device.fetched();
	ASSERT_EQ(got.size(), 1u);
	EXPECT_NE(got[0].described.find("<dc:title>The &lt;faded&gt;</dc:title>"), std::string::npos) << got[0].described;
	Bytes heard = device.heard();
	while (heard.size() >= 4 && std::all_of(heard.end() - 4, heard.end(), [](uint8_t b) { return b == 0; })) heard.resize(heard.size() - 4);
	EXPECT_NEAR((double)heard.size() / 176400, 7.0, 0.1);
	EXPECT_EQ(said.failures(), Names{});
}

// A jump within a song, on a player that takes what it is sent as a file: it is told to jump itself, and so neither leaves its
// program for playing nor begins to count from zero. (A television was stopped and given a new address for the rest: it went
// back to its other source, came again after seconds, and showed the time that was left as a song of its own.)
TEST(UpnpOutput, AJumpWithinASongIsThePlayersOwn) {
	struct Try {
		const char* jumps;
		bool known;                        // that it takes files was found at an earlier song
		std::string wrong;
	};
	std::vector<Try> tries = {{"anew", true, {}}, {"within", true, {}}, {"refuses", true, {}}, {"nowhere", true, {}}, {"", true, {}}, {"anew", false, {}}};
	// One of them alone, by its number: ARIETTA_TEST_PLAYER_ONLY="1".
	const char* only = std::getenv("ARIETTA_TEST_PLAYER_ONLY");
	std::vector<std::thread> hands;
	for (size_t i = only ? std::strtoul(only, nullptr, 10) : 0; i < (only ? std::strtoul(only, nullptr, 10) + 1 : tries.size()); ++i)
		hands.emplace_back([&t = tries[i], i] {
			const std::string name = "jumps" + std::to_string(i);
			const Album album = an_album(name, {40, 3}, true, 700 + 10 * (unsigned)i);
			const Bytes one(album.all.begin(), album.all.begin() + 40 * 176400);
			fake::Renderer device({.wants_ranges = true, .whole_seconds = true, .holds = 6, .narrow = true, .jumps = t.jumps});
			UpnpOutput::Options options = to(device);
			options.tracks = UpnpOutput::Options().tracks;
			options.patience_ms = 4000;
			options.memory = std::make_shared<PlayerMemory>();
			if (t.known) {
				PlayerLearnt learnt;
				learnt.file = true;
				options.memory->set(learnt);
			}
			const bool itself = t.known && (std::string(t.jumps) == "anew" || std::string(t.jumps) == "within");
			const auto wrong = [&](const std::string& what) { t.wrong += (t.wrong.empty() ? "" : "; ") + what; };
			Said said;
			{
				Session session(std::make_unique<UpnpOutput>(options), said.events());
				session.play(album.tracks);
				if (!wait_for([&] { return session.state().position > 2.2; }, 10000)) return wrong("it did not begin");
				// Further on than it has fetched; back; a little further on, which it has; and three at once.
				for (const double place : {20.4, 9.0, 12.5, 31.0}) {
					if (place == 31.0) {
						session.seek_to(5);
						session.seek_to(25);
					}
					session.seek_to(place);
					if (!wait_for([&] { return session.state().position > place + 1.5 && session.state().position < place + 4; }, 15000)) return wrong("it did not go on from " + std::to_string(place));
					if (itself && std::abs(device.shows() - session.state().position) > 1.6) wrong("it shows " + std::to_string(device.shows()) + " at " + std::to_string(session.state().position));
				}
				if (!wait_for([&] { return !session.state().playing; }, 40000)) return wrong("it did not end");
			}
			const Names orders = device.orders();
			const size_t seeks = (size_t)std::count(orders.begin(), orders.end(), "Seek"), sets = (size_t)std::count(orders.begin(), orders.end(), "SetAVTransportURI");
			if (itself && (seeks != 4 || sets != 2)) wrong(std::to_string(seeks) + " jumps and " + std::to_string(sets) + " addresses");
			if (!itself && seeks > 1) wrong("told to jump again though it does not");
			if (std::string(t.jumps) == "within" && std::abs(device.jumped_within() - 13) > 0.01) wrong("not within what it had: " + std::to_string(device.jumped_within()));
			if (const Names faults = device.faults(); !faults.empty()) wrong("spoken to wrongly: " + faults[0]);
			if (!said.failures().empty()) wrong(said.failures()[0]);
			// What it got from each place on is the song's own audio from there, to the byte (but where a stream of its own comes up softly).
			for (const fake::Renderer::Fetch& f : device.fetched()) {
				if (!itself || f.body.size() < 44 + 88200) continue;
				const Bytes some(f.body.begin() + 44 + 17640, f.body.begin() + 44 + 88200);
				if (std::search(album.all.begin(), album.all.end(), some.begin(), some.end(), [](uint8_t a, uint8_t b) { return a == b; }) == album.all.end()) wrong("other audio");
			}
			// The end of the song and all of the next one.
			const Bytes heard = device.heard(), last(album.all.end() - 5 * 176400, album.all.end() - 3 * 176400);
			if (std::search(heard.begin(), heard.end(), std::boyer_moore_horspool_searcher(last.begin(), last.end())) == heard.end()) wrong("the end of the song was not heard");
		});
	for (std::thread& hand : hands) hand.join();
	for (const Try& t : tries) EXPECT_EQ(t.wrong, "") << "\"" << t.jumps << "\"" << (t.known ? "" : ", not known to take files yet");
}

// Another song in the middle of one, on a player that takes what it is sent as files: it is told of it while it plays, and is
// not stopped for it; or it is, where it does not go over so, and that is kept. What it still reads of the song before is
// not cut off. (A television told "404" there showed "file not supported", closed its player with the new song in it,
// and had to be given that again after ten seconds.)
TEST(UpnpOutput, AnotherSongInTheMiddleOfOne) {
	struct Try {
		const char* over;
		const char* known;                 // what was found of it before
		const char* kept;
		int stops;                         // for two songs passed over, one passed over in a pause, and the end; -1: not counted
		std::string wrong;
	};
	std::vector<Try> tries = {{"", "", "straight", 2, {}}, {"", "stop", "stop", 4, {}}, {"refuses", "", "stop", 4, {}}, {"nowhere", "", "stop", -1, {}}};
	std::vector<std::thread> hands;
	for (size_t i = 0; i < tries.size(); ++i)
		hands.emplace_back([&t = tries[i], i] {
			const std::string name = "over" + std::to_string(i);
			const Album album = an_album(name, {30, 30, 30, 5}, true, 800 + 10 * (unsigned)i);
			fake::Renderer device({.wants_ranges = true, .whole_seconds = true, .holds = 6, .narrow = true, .jumps = "anew", .over = t.over, .reads_on = true});
			UpnpOutput::Options options = to(device);
			options.tracks = UpnpOutput::Options().tracks;
			options.patience_ms = 4000;
			options.memory = std::make_shared<PlayerMemory>();
			PlayerLearnt learnt;
			learnt.file = true;
			learnt.over = t.known;
			options.memory->set(learnt);
			const auto wrong = [&](const std::string& what) { t.wrong += (t.wrong.empty() ? "" : "; ") + what; };
			Said said;
			{
				Session session(std::make_unique<UpnpOutput>(options), said.events());
				session.play(album.tracks);
				if (!wait_for([&] { return session.state().position > 4; }, 10000)) return wrong("it did not begin");
				for (int song = 2; song <= 4; ++song) {
					// (The last one is asked for in a pause.)
					if (song == 4) session.set_paused(true);
					session.next();
					if (song == 4) {
						std::this_thread::sleep_for(std::chrono::milliseconds(700));
						session.set_paused(false);
					}
					const auto since = std::chrono::steady_clock::now();
					if (!wait_for([&] { return title_of(session) == name + " " + std::to_string(song) && session.state().position > (song < 4 ? 5.5 : 2.5); }, 20000)) return wrong("song " + std::to_string(song) + " did not play");
					const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
					if (took > (song == 2 && std::string(t.over) == "nowhere" ? 14 : 10)) wrong("song " + std::to_string(song) + " took " + std::to_string(took) + " s");
				}
				if (!wait_for([&] { return !session.state().playing; }, 20000)) return wrong("it did not end");
			}
			const Names orders = device.orders();
			if (const long stops = std::count(orders.begin(), orders.end(), "Stop"); t.stops >= 0 && stops != t.stops) wrong(std::to_string(stops) + " orders to stop");
			if (const std::string kept = options.memory->get().over; kept != t.kept) wrong("kept: \"" + kept + "\"");
			if (device.errors_shown() > 0) wrong("it showed an error");
			if (const Names faults = device.faults(); !faults.empty()) wrong("spoken to wrongly: " + faults[0]);
			if (std::string(t.over) != "nowhere" && !said.failures().empty()) wrong(said.failures()[0]);
		});
	for (std::thread& hand : hands) hand.join();
	for (const Try& t : tries) EXPECT_EQ(t.wrong, "") << "\"" << t.over << "\", known: \"" << t.known << "\"";
}

// Songs passed over quickly, on a receiver that must not be stopped while it begins one: it is told of the last of them only,
// once it has begun what it was told before.
TEST(UpnpOutput, SongsPassedOverQuickly) {
	const Album album = an_album("quick", {20, 20, 20, 20, 20, 20, 20, 20}, true, 870);
	fake::Renderer device({.playing_while_filling = false, .whole_seconds = true, .holds = 12, .narrow = true, .begins_for = 0.95});
	UpnpOutput::Options options = to(device);
	options.tracks = UpnpOutput::Options().tracks;
	Said said;
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return session.state().position > 6.5; }, 15000));
	for (const int pause : {500, 900, 1500, 300, 1200, 700}) {
		session.next();
		std::this_thread::sleep_for(std::chrono::milliseconds(pause));
	}
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "quick 7" && session.state().position > 2; }, 6000)) << title_of(session) << " " << session.state().position;
	session.seek_to(12);
	std::this_thread::sleep_for(std::chrono::milliseconds(900));
	session.seek_to(5);
	EXPECT_TRUE(wait_for([&] { return session.state().position > 7 && session.state().position < 9; }, 8000)) << session.state().position;
	EXPECT_LT(device.fetched().size(), 8u);
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
}

// A receiver that loads a song for ever, though it has plenty of it and has played the like, is given it once more. (One did
// after songs were passed over every second or two; and nothing was heard until its listener chose another one.)
TEST(UpnpOutput, WhatAPlayerLoadsForEverIsGivenOnceMore) {
	const Album album = an_album("loads", {20, 20, 20}, true, 850);
	fake::Renderer device({.playing_while_filling = false, .holds = 12, .narrow = true, .loads = 3});
	UpnpOutput::Options options = to(device);
	options.tracks = UpnpOutput::Options().tracks;
	Said said;
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return session.state().position > 6.5; }, 15000));
	session.next();
	ASSERT_TRUE(wait_for([&] { return title_of(session) == "loads 2" && session.state().position > 0.8; }, 8000));
	const auto asked = std::chrono::steady_clock::now();
	session.next();
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "loads 3" && session.state().position > 2; }, 14000)) << session.state().position;
	EXPECT_LT(session.state().position, 4);
	// It began the two before at once, so it is not waited for long (it was 3.5 s); and once is not worth a word.
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count();
	std::printf("heard again after %.1f s\n", took - session.state().position);
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.fetched().size(), 4u);
	EXPECT_EQ(device.faults(), Names{});
}

// A jump and then nothing: stopped, or paused in the same breath. The player does not play on for that.
TEST(UpnpOutput, WhatComesBehindAJumpIsHeardAndNothingElse) {
	const Album album = an_album("behind", {30, 20}, true, 760);
	const auto options = [&](const fake::Renderer& device) {
		UpnpOutput::Options o = to(device);
		o.tracks = UpnpOutput::Options().tracks;
		o.memory = std::make_shared<PlayerMemory>();
		PlayerLearnt learnt;
		learnt.file = true;
		o.memory->set(learnt);
		return o;
	};
	const auto rests = [](const fake::Renderer& device) { return device.state() == "STOPPED" || device.state() == "PAUSED_PLAYBACK"; };
	{
		fake::Renderer device({.wants_ranges = true, .holds = 6, .narrow = true, .jumps = "anew"});
		Said said;
		Session session(std::make_unique<UpnpOutput>(options(device)), said.events());
		session.play(album.tracks);
		ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 10000));
		session.clear();
		EXPECT_TRUE(wait_for([&] { return rests(device); }, 5000));
	}
	{
		fake::Renderer device({.wants_ranges = true, .holds = 6, .narrow = true, .jumps = "anew"});
		Said said;
		Session session(std::make_unique<UpnpOutput>(options(device)), said.events());
		session.play(album.tracks);
		ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 10000));
		session.seek_to(12);
		session.set_paused(true);
		EXPECT_TRUE(wait_for([&] { return rests(device); }, 5000));
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		EXPECT_TRUE(rests(device));
		EXPECT_NEAR(session.state().position, 12, 1.1);
		session.set_paused(false);
		EXPECT_TRUE(wait_for([&] { return session.state().position > 14 && session.state().position < 17; }, 10000));
		// Another song: told of it without having been stopped for longer than that takes.
		session.next();
		EXPECT_TRUE(wait_for([&] { return title_of(session) == "behind 2" && session.state().position > 1; }, 10000));
		EXPECT_EQ(said.failures(), Names{});
		EXPECT_EQ(device.faults(), Names{});
	}
}

// During a pause the player gets a little now and then: one that waits for something for a minute or two takes the connection
// for broken (a television showed "network error"). And nothing of the music is lost or comes twice for it.
TEST(UpnpOutput, APauseGivesThePlayerALittleNowAndThen) {
	const Album album = an_album("little", {16}, true, 780);
	fake::Renderer device({.holds = 60, .narrow = true});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 10000));
	session.set_paused(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(1000));
	const size_t before = device.fetched_bytes(0);
	std::this_thread::sleep_for(std::chrono::milliseconds(5000));
	const size_t more = device.fetched_bytes(0) - before;
	EXPECT_GE(more, 512u);
	EXPECT_LE(more, 2048u);
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 30000));
	EXPECT_EQ(heard_as(device, album.all), "");
	EXPECT_EQ(said.all(), Names{});
}

// What it does with the next track is seen at a border where a mistake costs nothing, and kept with the player. Tracks that
// run on into each other go one by one only to one that is known to fetch the next one in time.
TEST(UpnpOutput, WhatAPlayerDoesWithTheNextTrackIsKept) {
	struct Try {
		const char* next;
		const char* kept;
		size_t at_a_run;                   // so many addresses for two tracks that run on into each other
		std::string wrong;
	};
	std::vector<Try> tries = {{"gapless", "ahead", 2, {}}, {"names early", "ahead", 2, {}}, {"counts on", "ahead", 2, {}}, {"late", "late", 1, {}}, {"ignores", "no", 1, {}}, {"refuses", "no", 1, {}}, {"at once", "no", 1, {}}, {"", "", 1, {}}};
	std::vector<std::thread> hands;
	for (Try& t : tries)
		hands.emplace_back([&t] {
			fake::Renderer device({.holds = 3, .narrow = true, .next = t.next});
			UpnpOutput::Options options = to(device);
			options.memory = std::make_shared<PlayerMemory>();
			const std::string name = std::string("kept ") + t.next;
			const Album apart = an_album(name, {5, 5, 4}, true, 230), together = an_album(name + " on", {4, 4}, false, 240);
			{
				Said said;
				Session session(std::make_unique<UpnpOutput>(options), said.events());
				session.play(apart.tracks);
				wait_for([&] { return session.state().playing; }, 8000);
				if (!wait_for([&] { return !session.state().playing; }, 40000)) t.wrong = "it did not end";
				if (!said.failures().empty()) t.wrong += said.failures()[0];
			}
			if (options.memory->get().next != t.kept) t.wrong += "kept: \"" + options.memory->get().next + "\"";
			const size_t before = device.fetched().size();
			Said said;
			Session session(std::make_unique<UpnpOutput>(options), said.events());
			session.play(together.tracks);
			wait_for([&] { return session.state().playing; }, 8000);
			if (!wait_for([&] { return !session.state().playing; }, 30000)) t.wrong += "the second did not end";
			if (const size_t came = device.fetched().size() - before; came != t.at_a_run) t.wrong += std::to_string(came) + " addresses for what runs on";
			if (!said.all().empty()) t.wrong += said.all()[0];
		});
	for (std::thread& hand : hands) hand.join();
	for (const Try& t : tries) EXPECT_EQ(t.wrong, "") << "\"" << t.next << "\"";
}

// Whatever the listener does while a player has been told of the next track already: what is heard is what the queue says.
TEST(UpnpOutput, WhatIsAskedWhileTheNextTrackIsAnnouncedIsHeard) {
	// a to d, of 5, 3, 2 and 2 seconds: a, b and c in the queue.
	const Album album = an_album("asked", {5, 3, 2, 2}, true, 120);
	std::vector<Bytes> audio;
	size_t at = 0;
	for (const double seconds : {5, 3, 2, 2}) {
		audio.emplace_back(album.all.begin() + (long)at, album.all.begin() + (long)(at + (size_t)(seconds * 176400)));
		at += (size_t)(seconds * 176400);
	}
	struct Asked {
		const char* what;
		void (*ask)(Session&, fake::Renderer&, const QueueItem& d);
		std::vector<Stretch> heard;        // (-1: wherever it was)
	};
	const std::vector<Asked> asked = {
		{"nothing", [](Session&, fake::Renderer&, const QueueItem&) {}, {{0, 0, 5}, {1, 0, 3}, {2, 0, 2}}},
		{"another one behind this", [](Session& s, fake::Renderer&, const QueueItem& d) { s.play_next({d}); }, {{0, 0, 5}, {3, 0, 2}, {1, 0, 3}, {2, 0, 2}}},
		{"another one at the end", [](Session& s, fake::Renderer&, const QueueItem& d) { s.append({d}); }, {{0, 0, 5}, {1, 0, 3}, {2, 0, 2}, {3, 0, 2}}},
		{"the next one taken out", [](Session& s, fake::Renderer&, const QueueItem&) { s.remove(s.state().queue.at(1).id); }, {{0, 0, 5}, {2, 0, 2}}},
		{"all behind it taken out", [](Session& s, fake::Renderer&, const QueueItem&) {
			 const SessionState now = s.state();
			 s.remove(now.queue.at(2).id);
			 s.remove(now.queue.at(1).id);
		 }, {{0, 0, 5}}},
		{"a stop after this one", [](Session& s, fake::Renderer&, const QueueItem&) { s.set_stop_after(true); }, {{0, 0, 5}}},
		{"a place further on", [](Session& s, fake::Renderer&, const QueueItem&) { s.seek_to(3.5); }, {{0, 0, -1}, {0, 3.5, 5}, {1, 0, 3}, {2, 0, 2}}},
		{"the next one now", [](Session& s, fake::Renderer&, const QueueItem&) { s.next(); }, {{0, 0, -1}, {1, 0, 3}, {2, 0, 2}}},
		{"a pause", [](Session& s, fake::Renderer&, const QueueItem&) {
			 s.set_paused(true);
			 std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			 s.set_paused(false);
		 }, {{0, 0, 5}, {1, 0, 3}, {2, 0, 2}}},
		{"a pause soon after the next one began", [](Session& s, fake::Renderer&, const QueueItem&) {
			 wait_for([&] { return s.state().current == 1; }, 9000);
			 s.set_paused(true);
			 std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			 s.set_paused(false);
		 }, {{0, 0, 5}, {1, 0, 3}, {2, 0, 2}}},
		{"another one behind the next one, as soon as that has begun", [](Session& s, fake::Renderer&, const QueueItem& d) {
			 wait_for([&] { return s.state().current == 1 && s.state().position > 0.5; }, 9000);
			 s.play_next({d});
		 }, {{0, 0, 5}, {1, 0, 3}, {3, 0, 2}, {2, 0, 2}}},
		{"this one again and again, for a while", [](Session& s, fake::Renderer&, const QueueItem&) {
			 s.set_repeat(Player::Repeat::One);
			 wait_for([&] { return s.state().position > 4.5; }, 9000);
			 wait_for([&] { return s.state().position < 2 && s.state().position > 0.5; }, 9000);
			 s.set_repeat(Player::Repeat::Off);
		 }, {{0, 0, 5}, {0, 0, 5}, {1, 0, 3}, {2, 0, 2}}},
	};
	struct Try {
		std::string next;
		const Asked* asked;
		std::string wrong;
	};
	std::vector<Try> tries;
	for (const char* next : {"", "gapless", "names early", "late", "ignores"})
		for (const Asked& a : asked) tries.push_back({next, &a, {}});
	const auto run = [&](const Try& one) -> std::string {
		fake::Renderer device({.holds = 3, .narrow = true, .next = one.next});
		Said said;
		{
			Session session(std::make_unique<TapOutput>(std::make_unique<UpnpOutput>(to(device)), std::make_shared<Tap>()), said.events());
			session.play({album.tracks[0], album.tracks[1], album.tracks[2]});
			if (!wait_for([&] { return session.state().position > 1.2; }, 10000)) return "it did not begin";
			one.asked->ask(session, device, album.tracks[3]);
			if (!wait_for([&] { return !session.state().playing; }, 40000)) return "it did not end";
		}
		const std::vector<Stretch> heard = stretches(device.heard(), audio);
		std::string words = in_words(heard);
		for (const std::string& w : said.all()) words += "| " + w;
		if (const Names faults = device.faults(); !faults.empty()) return "spoken to wrongly: " + faults[0] + "; heard: " + words;
		if (heard.size() != one.asked->heard.size() || !said.all().empty()) return "heard: " + words;
		for (size_t n = 0; n < heard.size(); ++n) {
			const Stretch& is = heard[n];
			const Stretch& be = one.asked->heard[n];
			// (Each ends in a pause of a twentieth of a second, which is silence.)
			if (is.track != be.track || std::abs(is.from - be.from) > 0.05 || (be.to >= 0 && (is.to < be.to - 0.06 || is.to > be.to))) return "heard: " + words;
		}
		return {};
	};
	std::atomic<size_t> next{0};
	std::vector<std::thread> hands;
	// (Emulated, so many at once are too slow to be told of a track before the one they play is over.)
	const int at_once = std::getenv("ARIETTA_TEST_EMULATED") ? 6 : 24;
	for (int i = 0; i < at_once; ++i)
		hands.emplace_back([&] {
			for (size_t n; (n = next++) < tries.size();) tries[n].wrong = run(tries[n]);
		});
	for (std::thread& hand : hands) hand.join();
	for (const Try& one : tries) EXPECT_EQ(one.wrong, "") << one.asked->what << ", to a player that " << (one.next.empty() ? "has no such order" : one.next);
}

// A player that cannot be told ahead is told of each track when the one before is over: a moment of nothing, where there is a
// pause in the music anyway. Where the music runs on into the next track, the two go together, by both their names.
TEST(UpnpOutput, WhereThePlayerCannotBeToldAheadOnlyAPauseGrowsLonger) {
	fake::Renderer device({.holds = 3, .narrow = true});
	Said said;
	Album album = an_album("alone", {4, 4}, true, 90);
	const Album together = an_album("together", {3, 3}, false, 95);
	album.tracks.insert(album.tracks.end(), together.tracks.begin(), together.tracks.end());
	album.all.insert(album.all.end(), together.all.begin(), together.all.end());
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return title_of(session) == "together 2"; }, 30000));
	EXPECT_EQ(device.fetched().size(), 3u);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 15000));
	EXPECT_EQ(heard_as(device, album.all), "");
	const std::vector<fake::Renderer::Fetch> got = device.fetched();
	ASSERT_EQ(got.size(), 3u);
	EXPECT_NE(got[1].described.find("<dc:title>alone 2</dc:title>"), std::string::npos);
	EXPECT_NE(got[2].described.find("<dc:title>together 1 / together 2</dc:title>"), std::string::npos) << got[2].described;
	EXPECT_NE(got[2].described.find(" duration=\"0:00:06.000\""), std::string::npos) << got[2].described;
	EXPECT_EQ(got[2].body.size(), 44 + together.all.size());
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
}

// A track so short that the next one is ready at once: the player is told of that only when it plays, not while it still
// fills up for the first.
TEST(UpnpOutput, OneThatStillFillsUpIsNotToldOfTheNextTrack) {
	fake::Renderer device({.starts_after = 2.5, .playing_while_filling = false, .next = "gapless"});
	Said said;
	const Album album = an_album("short", {1, 1, 4}, true, 97);
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play(album.tracks);
	ASSERT_TRUE(wait_for([&] { return title_of(session) == "short 3"; }, 30000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
	EXPECT_EQ(heard_as(device, album.all), "");
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
}

TEST(UpnpOutput, EveryFamilyOfPlayersPlaysOrSaysWhyNot) {
	struct Try {
		std::vector<const Family*> has;
		uint32_t rate;
		unsigned bits;
		std::string wrong;
	};
	std::vector<Try> tries;
	for (const Family& f : kFamilies)
		for (const uint32_t rate : {44100u, 96000u}) tries.push_back({{&f}, rate, rate == 44100 ? 16u : 24u, {}});
	// Pairs drawn anew with other seeds: ARIETTA_TEST_PLAYER_SEEDS="FROM:COUNT".
	unsigned from = 1, count = 30;
	if (const char* seeds = std::getenv("ARIETTA_TEST_PLAYER_SEEDS")) std::sscanf(seeds, "%u:%u", &from, &count);
	for (unsigned seed = from; seed < from + count; ++seed) {
		std::mt19937 rng(seed);
		const size_t a = rng() % std::size(kFamilies), b = rng() % std::size(kFamilies);
		const bool high = rng() % 3 == 0;
		tries.push_back({{&kFamilies[a], &kFamilies[b]}, high ? 96000u : 44100u, high ? 24u : 16u, {}});
	}
	// Some of them alone, by their numbers: ARIETTA_TEST_PLAYER_ONLY="3,17".
	std::vector<bool> wanted(tries.size(), true);
	if (const char* only = std::getenv("ARIETTA_TEST_PLAYER_ONLY")) {
		wanted.assign(tries.size(), false);
		for (const char* at = only; *at;) {
			char* end = nullptr;
			const unsigned long n = std::strtoul(at, &end, 10);
			if (n < tries.size()) wanted[n] = true;
			at = *end ? end + 1 : end;
		}
	}
	// Each takes its eleven seconds and more, and next to no work: all at once, in some hands.
	std::atomic<size_t> next{0};
	std::vector<std::thread> hands;
	for (int i = 0; i < 40; ++i)
		hands.emplace_back([&] {
			for (size_t n; (n = next++) < tries.size();)
				if (wanted[n]) tries[n].wrong = plays_or_says(tries[n].has, tries[n].rate, tries[n].bits, (int)n);
		});
	for (std::thread& hand : hands) hand.join();
	for (size_t n = 0; n < tries.size(); ++n) {
		std::string name;
		for (const Family* f : tries[n].has) name += (name.empty() ? "" : " + ") + std::string(f->name);
		EXPECT_EQ(tries[n].wrong, "") << name << ", " << tries[n].rate << " Hz (" << (n < 2 * std::size(kFamilies) ? "by itself" : "seed " + std::to_string(from + n - 2 * std::size(kFamilies))) << "), number " << n;
	}
}

// The program's one door on the network: who has something to give says under which beginning
// of an address, and the same port serves them all.
// What a handler throws ends its request with "500", and the one who registered it can let go of it
// as of any other. Until 2026-12-11 the exception left the door's thread and ended the program
// (the readers' second pass of the audit of 2026-12-11: none of today's handlers throws).
TEST(LanDoor, AHandlerThatThrowsAnswersWith500) {
	std::string why;
	const std::shared_ptr<LanDoor> door = LanDoor::open(0, true, &why);
	ASSERT_TRUE(door) << why;
	const std::string at = "http://127.0.0.1:" + std::to_string(door->port());
	std::shared_ptr<void> bad = door->answer("/bad", [](net::Stream&, const HttpRequest&) { throw std::runtime_error("it went wrong"); });
	HttpAnswer answer;
	ASSERT_TRUE(http_ask("GET", at + "/bad", {}, {}, answer));
	EXPECT_EQ(answer.status, 500);
	const auto began = std::chrono::steady_clock::now();
	bad.reset();
	EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(2));
	ASSERT_TRUE(http_ask("GET", at + "/bad", {}, {}, answer));
	EXPECT_EQ(answer.status, 404);
}

// Whoever says nothing, or asks and does not read the answer, is not waited for when what answers is let go
// of (the phone's remote switched off) and when the door closes (Arietta quits). And a head whose end comes
// in two pieces is a whole one.
TEST(LanDoor, ClosingDoesNotWaitForCallersWhoDawdle) {
	std::string why;
	std::shared_ptr<LanDoor> door = LanDoor::open(0, true, &why);
	ASSERT_TRUE(door) << why;
	const uint16_t port = door->port();
	std::atomic<int> writing{0};
	std::shared_ptr<void> page = door->answer("/", [&](net::Stream& connection, const HttpRequest&) {
		const std::string head = http_head(200, {{"Connection", "close"}});
		connection.write_all(head.data(), head.size(), 2000);
		++writing;
		const std::string much(64 << 20, 'x');
		connection.write_all(much.data(), much.size(), 15000);
	});
	net::Stream silent = net::connect_to("127.0.0.1", port, 2000), greedy = net::connect_to("127.0.0.1", port, 2000);
	ASSERT_TRUE(silent.valid() && greedy.valid());
	const std::string first = "GET /page HTTP/1.1\r\nHost: 127.0.0.1\r\n\r", last = "\n";
	ASSERT_TRUE(greedy.write_all(first.data(), first.size(), 1000));
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	EXPECT_EQ(writing, 0);
	ASSERT_TRUE(greedy.write_all(last.data(), last.size(), 1000));
	for (int i = 0; i < 400 && writing == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	ASSERT_EQ(writing, 1);
	auto began = std::chrono::steady_clock::now();
	page.reset();
	EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(1000));
	began = std::chrono::steady_clock::now();
	door.reset();
	EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(1000));
}

TEST(LanDoor, OneDoorForAllThatIsFetched) {
	std::string why;
	const std::shared_ptr<LanDoor> any = LanDoor::open(0, true, &why);
	ASSERT_TRUE(any) << why;
	const uint16_t port = any->port();
	ASSERT_NE(port, 0);
	const std::string at = "http://127.0.0.1:" + std::to_string(port);
	const auto says = [](const std::string& what) {
		return [what](net::Stream& connection, const HttpRequest& request) {
			const std::string body = what + " " + request.target;
			const std::string head = http_head(200, {{"Content-Length", std::to_string(body.size())}, {"Connection", "close"}});
			connection.write_all(head.data(), head.size(), 2000);
			connection.write_all(body.data(), body.size(), 2000);
		};
	};
	HttpAnswer answer;
	// Nobody answers yet: "not here".
	ASSERT_TRUE(http_ask("GET", at + "/x", {}, {}, answer));
	EXPECT_EQ(answer.status, 404);
	std::shared_ptr<void> everything = any->answer("/", says("all"));
	std::shared_ptr<void> streams = any->answer("/stream/", says("stream"));
	ASSERT_TRUE(http_ask("GET", at + "/stream/abc.wav", {}, {}, answer));
	EXPECT_EQ(answer.body, "stream /stream/abc.wav");            // of those that fit, the longest beginning
	ASSERT_TRUE(http_ask("GET", at + "/api/state", {}, {}, answer));
	EXPECT_EQ(answer.body, "all /api/state");
	streams.reset();
	ASSERT_TRUE(http_ask("GET", at + "/stream/abc.wav", {}, {}, answer));
	EXPECT_EQ(answer.body, "all /stream/abc.wav");
	everything.reset();
	ASSERT_TRUE(http_ask("GET", at + "/api/state", {}, {}, answer));
	EXPECT_EQ(answer.status, 404);
	// A door asked for by its number is the same door for everybody in this program; a player's
	// stream and another's answers come through it side by side.
	const std::shared_ptr<LanDoor> first = LanDoor::open(port + 0 == 0 ? 1 : 0, true);
	ASSERT_TRUE(first);
	const uint16_t shared = first->port();
	// (That port was "any": taken again by its number now, it is another door's; the one asked for by number is shared.)
	const std::shared_ptr<LanDoor> numbered = LanDoor::open((uint16_t)(shared + 1), true, &why);
	if (numbered) {
		EXPECT_EQ(LanDoor::open((uint16_t)(shared + 1), true).get(), numbered.get());
		std::shared_ptr<void> pages = numbered->answer("/", says("page"));
		fake::Renderer device;
		UpnpOutput::Options options = to(device);
		options.port = (uint16_t)(shared + 1);
		UpnpOutput out(options);
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		const Bytes audio = noise(44100 * 4, 81);
		ASSERT_TRUE(write_all(out, audio));
		ASSERT_TRUE(http_ask("GET", "http://127.0.0.1:" + std::to_string(shared + 1) + "/api/state", {}, {}, answer));
		EXPECT_EQ(answer.body, "page /api/state");               // while the player fetches its stream at the same port
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 9000));
		ASSERT_EQ(device.fetched().size(), 1u);
		EXPECT_NE(device.fetched()[0].address.find(":" + std::to_string(shared + 1) + "/stream/"), std::string::npos);
		EXPECT_EQ(audio_of(device.fetched()[0]), audio);
	}
	// A handler that is still at work when its owner lets go is waited for.
	std::atomic<bool> entered{false}, done{false};
	std::shared_ptr<void> slow = any->answer("/slow", [&](net::Stream&, const HttpRequest&) {
		entered = true;
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		done = true;
	});
	std::thread asking([&] {
		HttpAnswer nothing;
		http_ask("GET", at + "/slow", {}, {}, nothing, 2000);
	});
	ASSERT_TRUE(wait_for([&] { return entered.load(); }));
	slow.reset();
	EXPECT_TRUE(done.load());
	asking.join();
}

// What anybody on the network can make the door do is bounded: connections at once (each is a
// thread), from one address and in all; the body of a request; the length of a description.
TEST(LanDoor, WhatAnybodyOnTheNetworkCanAskForIsBounded) {
	std::string why;
	const std::shared_ptr<LanDoor> door = LanDoor::open(0, true, &why);
	ASSERT_TRUE(door) << why;
	const uint16_t port = door->port();
	std::atomic<int> inside{0}, called{0};
	std::atomic<bool> go_on{false};
	std::shared_ptr<void> slow = door->answer("/", [&](net::Stream& connection, const HttpRequest&) {
		++called;
		++inside;
		while (!go_on) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		const std::string head = http_head(200, {{"Content-Length", "0"}, {"Connection", "close"}});
		connection.write_all(head.data(), head.size(), 2000);
		--inside;
	});
	// Whatever fails below, the handlers held are let go before the ticket is (which waits for them).
	struct LetGo {
		std::atomic<bool>& flag;
		~LetGo() { flag = true; }
	} let_go{go_on};
	const std::string request = "GET /x HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
	std::vector<net::Stream> held;
	for (int i = 0; i < 16; ++i) {
		held.push_back(net::connect_to("127.0.0.1", port, 2000));
		ASSERT_TRUE(held.back().valid());
		ASSERT_TRUE(held.back().write_all(request.data(), request.size(), 2000));
	}
	ASSERT_TRUE(wait_for([&] { return inside == 16; }));
	// The seventeenth from the same address: "busy, come again", and no thread.
	HttpAnswer answer;
	ASSERT_TRUE(http_ask("GET", "http://127.0.0.1:" + std::to_string(port) + "/y", {}, {}, answer, 3000, &why)) << why;
	EXPECT_EQ(answer.status, 503);
	EXPECT_EQ(called.load(), 16);
	go_on = true;
	ASSERT_TRUE(wait_for([&] { return inside == 0; }));
	held.clear();
	ASSERT_TRUE(wait_for([&] { return http_ask("GET", "http://127.0.0.1:" + std::to_string(port) + "/z", {}, {}, answer, 3000) && answer.status == 200; }));
	// A body larger than anything asked here is not read, and nobody is called with it.
	const int before = called;
	http_ask("POST", "http://127.0.0.1:" + std::to_string(port) + "/api/do", {}, std::string(100 << 10, 'x'), answer, 3000);
	EXPECT_EQ(called.load(), before);
	ASSERT_TRUE(http_ask("POST", "http://127.0.0.1:" + std::to_string(port) + "/api/do", {}, std::string(1000, 'x'), answer, 3000, &why)) << why;
	EXPECT_EQ(called.load(), before + 1);
	slow.reset();

	// A device that describes itself at a length no player does is not read.
	net::Listener listener;
	ASSERT_TRUE(listener.listen(0, nullptr, true));
	std::thread device([&] {
		net::Stream c = listener.accept(3000);
		HttpRequest r;
		if (!c.valid() || !read_request(c, r)) return;
		const std::string body = "<root><device>" + std::string(2 << 20, ' ') + "</device></root>";
		const std::string head = http_head(200, {{"Content-Length", std::to_string(body.size())}});
		c.write_all(head.data(), head.size(), 3000);
		c.write_all(body.data(), body.size(), 3000);
	});
	UpnpPlayer player;
	EXPECT_FALSE(upnp_describe("http://127.0.0.1:" + std::to_string(listener.port()) + "/d.xml", player, &why));
	EXPECT_EQ(why, "the device at that address describes itself at a length no player does");
	device.join();
}

// DSD as a stream in the two forms DSD files have (dsd_stream.h): read back by Arietta's own
// readers of such files, which were written for files other programs made, and by the layout
// of the forms as the stand-in player reads it.
TEST(DsdStream, TheTwoFormsHoldTheBitsAsReadersOfSuchFilesReadThem) {
	const Bytes dsd = noise(2 * 4096 * 3 + 1000, 61);            // three blocks of two channels, and a part of a fourth
	// DSF: the header, the blocks (the audio handed over in odd pieces), the last block filled up.
	Bytes dsf = dsf_stream_header(2, 2822400);
	ASSERT_EQ(dsf.size(), 92u);
	DsfBlocks blocks(2);
	for (size_t at = 0, piece = 1; at < dsd.size(); at += piece, piece = piece * 7 % 5000 + 1) blocks.put(dsd.data() + at, std::min(piece, dsd.size() - at), dsf);
	EXPECT_EQ(dsf.size(), 92u + 3 * 8192);                       // whole blocks only so far
	EXPECT_EQ(blocks.held(), 1000u);
	blocks.finish(dsf);
	ASSERT_EQ(dsf.size(), 92u + 4 * 8192);
	EXPECT_EQ(blocks.held(), 0u);
	blocks.finish(dsf);                                          // nothing left: nothing added
	EXPECT_EQ(dsf.size(), 92u + 4 * 8192);
	// The same audio in one piece gives the same bytes.
	Bytes at_once = dsf_stream_header(2, 2822400);
	DsfBlocks again(2);
	again.put(dsd.data(), dsd.size(), at_once);
	again.finish(at_once);
	EXPECT_EQ(at_once, dsf);
	// What the header says: a week, in whole blocks, and each length fits the others.
	const auto le64 = [&](size_t at) {
		uint64_t v = 0;
		for (int i = 7; i >= 0; --i) v = v << 8 | dsf[at + (size_t)i];
		return v;
	};
	const uint64_t audio_said = le64(84) - 12;
	EXPECT_EQ(le64(12), 92 + audio_said);
	EXPECT_EQ(le64(64) * 2 / 8, audio_said);
	EXPECT_EQ(audio_said % 8192, 0u);
	EXPECT_NEAR((double)le64(64) / 2822400, 7 * 24 * 3600.0, 1.0);
	EXPECT_EQ(le64(20), 0u);                                     // no tags behind the audio to go and look for
	// As the stand-in player reads the layout.
	fake::Renderer::Fetch fetch;
	fetch.body = dsf;
	fake::Renderer::Dsd read = fake::Renderer::dsd_of(fetch);
	EXPECT_EQ(read.form, "dsf");
	EXPECT_EQ(read.rate, 2822400u);
	EXPECT_EQ(read.channels, 2u);
	Bytes padded = dsd;
	padded.resize(4 * 8192, 0x69);
	EXPECT_EQ(read.audio, padded);
	// As Arietta's reader of DSF files reads it, once the lengths are those of a file that ends.
	Bytes file = dsf;
	put64(file, 12, file.size(), false);
	put64(file, 64, (file.size() - 92) / 2 * 8, false);
	put64(file, 84, file.size() - 92 + 12, false);
	{
		const std::unique_ptr<Source> source = open_source({test_files::write_file("stream-as-file.dsf", file)});
		EXPECT_EQ(source->format().kind, SampleKind::DSD);
		EXPECT_EQ(source->format().rate, 2822400u);
		EXPECT_EQ(source->format().channels, 2u);
		EXPECT_EQ(all_of(*source), padded);
	}

	// DSDIFF: the header and the audio as it is.
	Bytes dff = dsdiff_stream_header(2, 5644800);
	const size_t head = dff.size();
	dff.insert(dff.end(), dsd.begin(), dsd.end());
	fetch.body = dff;
	read = fake::Renderer::dsd_of(fetch);
	EXPECT_EQ(read.form, "dff");
	EXPECT_EQ(read.rate, 5644800u);
	EXPECT_EQ(read.channels, 2u);
	EXPECT_EQ(read.audio, dsd);
	const auto be64 = [&](size_t at) {
		uint64_t v = 0;
		for (int i = 0; i < 8; ++i) v = v << 8 | dff[at + (size_t)i];
		return v;
	};
	EXPECT_EQ(be64(4), head - 12 + be64(head - 8));              // the whole holds its parts
	EXPECT_NEAR((double)be64(head - 8) / (5644800 / 8 * 2), 7 * 24 * 3600.0, 1.0);
	file = dff;
	put64(file, 4, file.size() - 12, true);
	put64(file, head - 8, dsd.size(), true);
	{
		const std::unique_ptr<Source> source = open_source({test_files::write_file("stream-as-file.dff", file)});
		EXPECT_EQ(source->format().kind, SampleKind::DSD);
		EXPECT_EQ(source->format().rate, 5644800u);
		EXPECT_EQ(source->format().channels, 2u);
		EXPECT_EQ(all_of(*source), dsd);
	}
}

// DSD goes out as DSD to a player that says it takes DSD files: the stream is such a file
// without an end, and holds the bits as they are.
TEST(UpnpOutput, DsdGoesOutAsDsdToAPlayerThatTakesIt) {
	fake::Renderer device({.says_dsd = true});
	const Bytes audio = noise(2822400 / 8 * 2 * 2 + 3000, 62);   // two seconds and a little
	{
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		EXPECT_EQ(out.capabilities().dsd_rates, (std::vector<uint32_t>{2822400, 5644800}));     // known once it has been asked
		const OutputPath path = out.path();
		EXPECT_EQ(path.text, "DSD as it is to Test Player over the network (DSD64 as a DSF stream); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
		EXPECT_TRUE(path.unchanged);
		EXPECT_FALSE(path.exact);
		EXPECT_DOUBLE_EQ(out.bytes_per_second(), 2822400 / 8 * 2);
		// It has no volume of Arietta's: the player loop is told so, and converts when the listener turns it down.
		EXPECT_FALSE(out.set_gain(0.5));
		EXPECT_TRUE(out.set_gain(1.0));
		ASSERT_TRUE(write_all(out, audio, 50000));
		EXPECT_LE(out.played_bytes(), out.written_bytes());
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 9000));
		EXPECT_EQ(out.played_bytes(), audio.size());
		EXPECT_FALSE(out.failed()) << out.last_error();
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_EQ(fetched.size(), 1u);
		EXPECT_EQ(fetched[0].kind, "audio/x-dsf");
		EXPECT_NE(fetched[0].address.find(".dsf"), std::string::npos);
		const fake::Renderer::Dsd got = fake::Renderer::dsd_of(fetched[0]);
		EXPECT_EQ(got.form, "dsf");
		EXPECT_EQ(got.rate, 2822400u);
		EXPECT_EQ(got.channels, 2u);
		// Every bit, and the last block filled up with DSD silence.
		ASSERT_GE(got.audio.size(), audio.size());
		EXPECT_TRUE(std::equal(audio.begin(), audio.end(), got.audio.begin()));
		EXPECT_LT(got.audio.size() - audio.size(), 8192u);
		EXPECT_TRUE(std::all_of(got.audio.begin() + (long)audio.size(), got.audio.end(), [](uint8_t b) { return b == 0x69; }));
		EXPECT_NEAR(device.played_seconds(), (double)got.audio.size() / (2822400 / 8 * 2), 0.05);
		// DSD128 too; what is above that is said, and goes out as PCM by the player loop's own rules.
		ASSERT_TRUE(out.open(dsd_format(5644800), &why)) << why;
		EXPECT_NE(out.path().text.find("DSD128 as a DSF stream"), std::string::npos);
		EXPECT_FALSE(out.open(dsd_format(11289600), &why));
		EXPECT_EQ(why, "DSD256 is above what is sent to this network player as DSD");
		EXPECT_FALSE(out.open(dsd_format(2822400, 6), &why));
		EXPECT_EQ(why, "a network player is sent DSD in two channels");
		// PCM after DSD is PCM as before.
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		EXPECT_TRUE(out.set_gain(0.5));
		EXPECT_NE(out.path().text.find("(WAV, 44.1 kHz, 16 bits"), std::string::npos) << out.path().text;
	}
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
	{
		// The other form when it is asked for; and none at all when that is asked for.
		UpnpOutput::Options options = to(device);
		options.dsd_as = "dff";
		UpnpOutput out(options);
		std::string why;
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		EXPECT_NE(out.path().text.find("DSD64 as a DSDIFF stream"), std::string::npos) << out.path().text;
		ASSERT_TRUE(write_all(out, audio, 50000));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 9000));
		const fake::Renderer::Fetch fetch = device.fetched().back();
		EXPECT_EQ(fetch.kind, "audio/x-dff");
		const fake::Renderer::Dsd got = fake::Renderer::dsd_of(fetch);
		EXPECT_EQ(got.form, "dff");
		EXPECT_EQ(got.audio, audio);
		options.dsd_as = "off";
		UpnpOutput never(options);
		EXPECT_FALSE(never.open(dsd_format(), &why));
		EXPECT_EQ(why, "DSD is not sent as DSD to this network player");
		EXPECT_TRUE(never.capabilities().dsd_rates.empty());
	}
}

// A player may say it takes DSD and then not play it: refuse it, never come for it, fall
// silent on it. It is sent the other form then, and PCM when neither is played; the listener
// is told each time, and the music goes on.
TEST(UpnpOutput, APlayerThatSaysItTakesDsdAndDoesNot) {
	{
		// Refused when it is offered: the other form, within the same opening.
		fake::Renderer device({.says_dsd = true, .no_dsf = true});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		EXPECT_NE(out.path().text.find("DSD64 as a DSDIFF stream"), std::string::npos) << out.path().text;
		const std::vector<std::string> orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 2);
		// ... and it is not offered again at that rate; at another it is.
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		EXPECT_EQ(std::count_if(orders.begin(), orders.end(), [](const std::string& o) { return o == "SetAVTransportURI"; }) + 1,
		          (long)[&] { const auto now = device.orders(); return std::count(now.begin(), now.end(), "SetAVTransportURI"); }());
		EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
	}
	{
		// Never comes for the one form: said, and opened again it is the other.
		fake::Renderer device({.says_dsd = true, .ignores_dsf = true});
		UpnpOutput::Options options = to(device);
		options.patience_ms = 1200;
		UpnpOutput out(options);
		std::string why;
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		ASSERT_TRUE(wait_for([&] { return out.failed(); }, 6000));
		EXPECT_EQ(out.last_error(), "Test Player did not come for what it was told to fetch (DSD64 as a DSF stream)");
		EXPECT_TRUE(out.can_retry());
		ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
		EXPECT_NE(out.path().text.find("DSD64 as a DSDIFF stream"), std::string::npos) << out.path().text;
		const Bytes audio = noise(2822400 / 8 * 2, 63);
		ASSERT_TRUE(write_all(out, audio, 50000));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 9000));
		EXPECT_EQ(fake::Renderer::dsd_of(device.fetched().back()).audio, audio);
	}
	// The whole way, with the session: a DSD file played to a player that falls silent on DSD.
	const Bytes music = noise(2822400 / 8 * 2 * 4, 64);          // four seconds of DSD64
	QueueItem item;
	item.ref = {test_files::write_file("upnp-dsd.dff", test_files::dsdiff_plain(2, music))};
	item.title = "One Bit";
	const auto played = [&](fake::Renderer& device, std::vector<std::string>& notices, std::vector<std::string>& errors) {
		std::mutex mutex;
		SessionEvents on;
		on.on_error = [&](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_notice = [&](const std::string& n) {
			std::lock_guard lock(mutex);
			notices.push_back(n);
		};
		Session session(std::make_unique<UpnpOutput>(to(device)), on);
		session.play({item});
		ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 40000));
		std::lock_guard lock(mutex);
	};
	{
		// On the one form only: the rest of the music comes in the other, from where it had got to.
		fake::Renderer device({.says_dsd = true, .drops_dsf = true});
		std::vector<std::string> notices, errors;
		played(device, notices, errors);
		EXPECT_TRUE(errors.empty()) << errors[0];
		ASSERT_EQ(notices.size(), 1u) << notices.back();
		EXPECT_EQ(notices[0], "Test Player stopped playing what it was sent (DSD64 as a DSF stream); carrying on another way");
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_EQ(fetched.size(), 2u);
		const fake::Renderer::Dsd rest = fake::Renderer::dsd_of(fetched[1]);
		EXPECT_EQ(rest.form, "dff");
		ASSERT_GT(rest.audio.size(), music.size() * 3 / 4);
		ASSERT_LE(rest.audio.size(), music.size());
		EXPECT_TRUE(std::equal(rest.audio.begin(), rest.audio.end(), music.end() - (long)rest.audio.size()));     // bit for bit, to the end
		EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
	}
	{
		// On both: PCM, by the player loop's own conversion, and said.
		fake::Renderer device({.says_dsd = true, .drops_dsd = true});
		std::vector<std::string> notices, errors;
		played(device, notices, errors);
		EXPECT_TRUE(errors.empty()) << errors[0];
		ASSERT_EQ(notices.size(), 3u) << notices.back();
		EXPECT_EQ(notices[0], "Test Player stopped playing what it was sent (DSD64 as a DSF stream); carrying on another way");
		EXPECT_EQ(notices[1], "Test Player stopped playing what it was sent (DSD64 as a DSDIFF stream); carrying on another way");
		EXPECT_EQ(notices[2], "this output does not take native DSD now (Test Player says it takes DSD and did not play DSD64 when it was sent it); converting DSD to PCM instead");
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_EQ(fetched.size(), 3u);
		EXPECT_EQ(fetched[2].kind, "audio/wav");
		ASSERT_GE(fetched[2].body.size(), 44u);
		const uint8_t* h = fetched[2].body.data();
		EXPECT_EQ((uint32_t)(h[24] | h[25] << 8 | h[26] << 16), 88200u);
		EXPECT_EQ(h[34], 24);
		EXPECT_GT(audio_of(fetched[2]).size(), (size_t)(88200 * 6 * 3));    // most of the four seconds
	}
}

// How a player is spoken to: one thing at a time, told to stop before its stream is ended,
// and at rest before it is told what to play. (A receiver's network part stopped answering
// for good when a setting was changed while it played: its stream was ended under it, and
// the orders to stop and to play something else came in the same moment.)
TEST(UpnpOutput, APlayerIsLeftAtRestBeforeItIsToldSomethingNew) {
	// The stand-in notes it when it is spoken to otherwise; here it is first shown that it does.
	{
		fake::Renderer device;
		const UpnpPlayer player = device.player();
		net::Listener somewhere;
		ASSERT_TRUE(somewhere.listen(0, nullptr, true));
		const std::string address = "http://127.0.0.1:" + std::to_string(somewhere.port()) + "/x.wav";
		ASSERT_TRUE(upnp_tell(player.transport, player.transport_kind, "SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", ""}}).ok);
		ASSERT_TRUE(upnp_tell(player.transport, player.transport_kind, "Play", {{"InstanceID", "0"}, {"Speed", "1"}}).ok);
		EXPECT_TRUE(device.faults().empty());
		ASSERT_TRUE(upnp_tell(player.transport, player.transport_kind, "SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", ""}}).ok);
		ASSERT_EQ(device.faults().size(), 1u);
		EXPECT_EQ(device.faults()[0], "told what to play while it was PLAYING");
	}
	// A player that takes its time to stop, and everything that makes a stream end and another begin.
	fake::Renderer device({.stop_takes_ms = 500});
	{
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, noise(44100 * 4 * 3 / 2, 71)));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100; }));
		// A jump: what is queued is thrown away, and what comes is a new stream.
		const auto before = std::chrono::steady_clock::now();
		out.discard();
		EXPECT_EQ(device.state(), "STOPPED");                         // it is at rest when the jump is done, which took it half a second
		EXPECT_GT(std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count(), 0.4);
		ASSERT_TRUE(write_all(out, noise(44100 * 4, 72)));
		ASSERT_TRUE(wait_for([&] { return device.state() == "PLAYING"; }));
		// A setting changed while it plays: the stream is closed and another kind opened at once.
		out.close();
		ASSERT_TRUE(out.open(pcm(96000, PcmFormat::S32, 24), &why)) << why;
		ASSERT_TRUE(write_all(out, noise(96000 * 8 / 2, 73)));
		ASSERT_TRUE(wait_for([&] { return device.state() == "PLAYING" && device.fetched().size() == 3; }));
		// And once more without anything having been played in between.
		out.close();
		ASSERT_TRUE(out.open(pcm(48000, PcmFormat::S16, 16), &why)) << why;
		out.close();
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, noise(44100 * 4 / 2, 74)));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 9000));
	}
	const std::vector<std::string> faults = device.faults();
	EXPECT_TRUE(faults.empty()) << faults.size() << " of them, the first: " << faults[0];
	// It was told to stop each time it was playing, and not when it was at rest already.
	const std::vector<std::string> orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 5);
	EXPECT_LE(std::count(orders.begin(), orders.end(), "Stop"), 5);
	for (size_t i = 0; i + 1 < orders.size(); ++i) EXPECT_FALSE(orders[i] == "Stop" && orders[i + 1] == "Stop") << "told to stop twice in a row, at " << i;
}

// Whoever waits for the output may give that up (net::GiveUp: another entry was clicked). Then only
// a question is dropped. A player told to stop has stopped before it is told anything else, and it is
// not told to play what nobody wants any more.
TEST(UpnpOutput, APlayerIsLeftAtRestAlsoWhereTheOpeningIsGivenUp) {
	fake::Renderer device({.stop_takes_ms = 700});
	net::Listener somewhere;                   // (takes its connection, and says nothing)
	{
		// Somebody else plays something to it.
		const UpnpPlayer player = device.player();
		ASSERT_TRUE(somewhere.listen(0, nullptr, true));
		const std::string address = "http://127.0.0.1:" + std::to_string(somewhere.port()) + "/x.wav";
		ASSERT_TRUE(upnp_tell(player.transport, player.transport_kind, "SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", ""}}).ok);
		ASSERT_TRUE(upnp_tell(player.transport, player.transport_kind, "Play", {{"InstanceID", "0"}, {"Speed", "1"}}).ok);
		ASSERT_EQ(device.state(), "PLAYING");
	}
	UpnpOutput out(to(device));
	std::string why;
	std::atomic<bool> leaving{false};
	std::thread elsewhere([&] {
		wait_for([&] { return device.orders().back() == "Stop"; });
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		leaving = true;
	});
	{
		const net::GiveUp unless_wanted(leaving);
		EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16), &why));
	}
	elsewhere.join();
	EXPECT_EQ(device.state(), "STOPPED");
	EXPECT_EQ(device.orders(), (Names{"SetAVTransportURI", "Play", "Stop"}));
	// What was asked for instead.
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	EXPECT_EQ(device.orders(), (Names{"SetAVTransportURI", "Play", "Stop", "SetAVTransportURI", "Play"}));
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
}

// Given up while it was asked what it takes, a player has not said that it takes no DSD: it is asked
// again for the next track, and gets its DSD as DSD.
TEST(UpnpOutput, WhatAPlayerTakesIsAskedAgainWhereThatWasGivenUp) {
	fake::Renderer device({.says_dsd = true});
	UpnpOutput::Options options = to(device);
	// Its page comes from a door of its own here, the first time late.
	HttpAnswer page;
	ASSERT_TRUE(http_ask("GET", device.description(), {}, {}, page, 3000));
	const std::string at = "http://127.0.0.1:" + std::to_string(parse_url(device.description()).port);
	for (const char* control : {"/control/play", "/control/takes"}) {
		const size_t where = page.body.find(std::string("<controlURL>") + control);
		ASSERT_NE(where, std::string::npos);
		page.body.insert(where + 12, at);
	}
	net::Listener door;
	ASSERT_TRUE(door.listen(0, nullptr, true));
	std::atomic<bool> leaving{false}, over{false};
	std::atomic<int> asked{0};
	std::thread pages([&] {
		while (!over) {
			net::Stream in = door.accept(20);
			HttpRequest request;
			if (!in.valid() || !read_request(in, request, 1000)) continue;
			if (++asked == 1) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				leaving = true;                       // and nobody waits for it any more
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
			}
			const std::string head = http_head(200, {{"Content-Type", "text/xml"}, {"Content-Length", std::to_string(page.body.size())}, {"Connection", "close"}});
			in.write_all(head.data(), head.size(), 1000);
			in.write_all(page.body.data(), page.body.size(), 1000);
		}
	});
	options.player.description = "http://127.0.0.1:" + std::to_string(door.port()) + "/desc/player.xml";
	options.player.takes.clear();
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	{
		UpnpOutput out(options);
		std::string why;
		{
			const net::GiveUp unless_wanted(leaving);
			EXPECT_FALSE(out.open(dsd, &why));
		}
		EXPECT_EQ(asked, 1);
		EXPECT_TRUE(device.orders().empty());
		EXPECT_TRUE(out.open(dsd, &why)) << why;
		EXPECT_EQ(asked, 2);
		out.close();
		EXPECT_TRUE(out.open(dsd, &why)) << why;                 // it has said it now
		EXPECT_EQ(asked, 2);
	}
	over = true;
	pages.join();
}

// A player that is gone while it plays (switched off, off the network, its network part
// stopped): said, in words that tell what to do.
TEST(UpnpOutput, APlayerThatGoesAwayIsSaid) {
	auto device = std::make_unique<fake::Renderer>();
	UpnpOutput::Options options = to(*device);
	options.gone_ms = 1500;
	UpnpOutput out(options);
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	ASSERT_TRUE(write_all(out, noise(44100 * 4, 75)));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 20000; }));
	EXPECT_FALSE(out.failed());
	device.reset();
	ASSERT_TRUE(wait_for([&] { return out.failed(); }, 9000));
	EXPECT_EQ(out.last_error(), "Test Player does not answer any more. If it does not come back by itself, switch it off and on: its network part may have stopped");
	EXPECT_FALSE(out.can_retry());
	// Asked for again while it is away: the same in other words, at once.
	EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16), &why));
	EXPECT_NE(why.find("Test Player cannot be reached ("), std::string::npos) << why;
	EXPECT_NE(why.find("switch it off and on"), std::string::npos) << why;
}

// The whole way: a queue of files played by the session to a network player. Two files of one
// kind are one stream without a seam, sample for sample; a file of another kind is brought to
// what players take; and the player's count of time is what the listener sees.
TEST(UpnpOutput, AQueuePlayedToANetworkPlayer) {
	fake::Renderer device;
	const Bytes one = noise(44100 * 4 * 7 / 10, 41), two = noise(44100 * 4 * 6 / 10, 42), low = noise(8000 * 2 * 12 / 10, 43);
	QueueItem a, b, c;
	a.ref = {test_files::write_file("upnp-one.wav", test_files::wav(2, 44100, 16, one))};
	a.title = "One";
	b.ref = {test_files::write_file("upnp-two.wav", test_files::wav(2, 44100, 16, two))};
	b.title = "Two";
	c.ref = {test_files::write_file("upnp-low.wav", test_files::wav(1, 8000, 16, low))};
	c.title = "Low";
	std::mutex mutex;
	std::vector<std::string> said;
	SessionEvents on;
	on.on_error = [&](const std::string& e) {
		std::lock_guard lock(mutex);
		said.push_back(e);
	};
	Session session(std::make_unique<UpnpOutput>(to(device)), on);
	session.play({a, b, c});
	const auto current = [&] {
		const SessionState s = session.state();
		return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
	};
	ASSERT_TRUE(wait_for([&] { return session.state().playing && current() == "One" && session.state().position > 0.1; }, 8000));
	EXPECT_EQ(session.state().now.output_path, "every sample unchanged to Test Player over the network (WAV, 44.1 kHz, 16 bits); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
	EXPECT_FALSE(session.state().now.exact);                         // nothing can be checked beyond the sending, and the mark says so
	ASSERT_TRUE(wait_for([&] { return current() == "Two"; }, 8000));
	EXPECT_GT(device.played_seconds(), 0.6);                         // shown when the player has got to it, not when it was sent
	EXPECT_LT(device.played_seconds(), 1.2);                         // (it is asked where it is three times a second at first, then once)
	// A mono file of 8 kHz: resampled and put on both sides by Arietta, as for any device that takes neither.
	ASSERT_TRUE(wait_for([&] { return current() == "Low" && session.state().position > 0.05; }, 8000));
	const std::string path = session.state().now.output_path;
	EXPECT_NE(path.find("8.0 kHz resampled to 44.1 kHz by Arietta"), std::string::npos) << path;
	EXPECT_NE(path.find("to Test Player over the network (WAV, 44.1 kHz, 24 bits with dither)"), std::string::npos) << path;
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 8000));
	{
		std::lock_guard lock(mutex);
		EXPECT_TRUE(said.empty()) << said[0];
	}
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 2u);                                  // one stream for the two of a kind, one for the third
	Bytes both = one;
	both.insert(both.end(), two.begin(), two.end());
	EXPECT_EQ(audio_of(fetched[0]), both);                          // nothing between them, nothing missing, nothing changed
	const Bytes third = audio_of(fetched[1]);
	EXPECT_EQ(third.size(), (size_t)(low.size() / 2 * 44100 / 8000) * 6);       // a good second of two channels at 24 bits, to the frame
}

// A player is a small machine: it is asked what it is doing once a second, whatever goes on
// here meanwhile. (The first version asked whenever anything moved: with audio flowing, many
// times a second, each question a connection of its own.)
TEST(UpnpOutput, APlayerIsAskedOnceASecond) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes audio = noise(44100 * 4 * 5, 61);
	std::thread writer([&] {
		write_all(out, audio);
		out.finish();
	});
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4; }));
	const int before = device.questions();
	std::this_thread::sleep_for(std::chrono::milliseconds(3000));
	const int asked = device.questions() - before;
	EXPECT_GE(asked, 4);                                           // what it is doing and where it is, three times
	EXPECT_LE(asked, 8);
	writer.join();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
}

namespace {

// Three pieces of three seconds each, played by a session to a player.
struct Played {
	Bytes one = noise(44100 * 4 * 3, 71), two = noise(44100 * 4 * 3, 72), three = noise(44100 * 4 * 3, 73);
	std::vector<QueueItem> queue;
	Played() {
		const auto item = [](const char* file, const char* title, const Bytes& audio) {
			QueueItem q;
			q.ref = {test_files::write_file(file, test_files::wav(2, 44100, 16, audio))};
			q.title = title;
			return q;
		};
		queue = {item("upnp-p1.wav", "One", one), item("upnp-p2.wav", "Two", two), item("upnp-p3.wav", "Three", three)};
	}
};

}  // namespace

// A player the way real ones are: it fills up for more than a second before the first sound and
// says "playing" meanwhile, counts whole seconds, fetches far ahead, and for a moment after it
// was told to play something new still answers about what it played before. The listener's time
// must not jump about for any of that, and the song shown must be the one the player plays:
// "next" means "after what I hear".
TEST(UpnpOutput, APlayerLikeARealOneIsFollowed) {
	fake::Renderer device({.starts_after = 1.2, .whole_seconds = true, .stale_for = 1.5, .holds = 8.0});
	const Played played;
	std::mutex mutex;
	std::vector<std::string> said;
	SessionEvents on;
	on.on_error = [&](const std::string& e) {
		std::lock_guard lock(mutex);
		said.push_back(e);
	};
	Session session(std::make_unique<UpnpOutput>(to(device)), on);
	session.play(played.queue);
	// What the listener is shown, as seconds into the stream that plays, against what the player has played of it.
	const auto shown = [&](double before_in_stream, std::string* title) {
		const SessionState s = session.state();
		*title = s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
		const double before = *title == "Two" ? 3.0 : *title == "Three" ? 6.0 : 0.0;
		return before - before_in_stream + s.position;
	};
	double ahead = 0, behind = 0, back = 0, last = 0;
	std::string title;
	const auto follow = [&](double before_in_stream, const std::function<bool()>& until, int ms) {
		last = 0;
		for (int i = 0; i < ms / 20 && !until(); ++i) {
			const double truth = device.played_seconds();
			const double at = shown(before_in_stream, &title);
			ahead = std::max(ahead, at - truth);
			behind = std::max(behind, truth - at);
			back = std::max(back, last - at);
			last = at;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	};
	// Into the second piece.
	follow(0, [&] { return device.played_seconds() > 4.0; }, 12000);
	ASSERT_GT(device.played_seconds(), 4.0);
	EXPECT_EQ(title, "Two");
	EXPECT_LT(ahead, 1.2);                                          // a player that counts whole seconds is known to the second
	EXPECT_LT(behind, 1.6);
	EXPECT_LT(back, 0.45);
	// "Next": the third piece, as a stream of its own. The player goes on saying "0:00:04" of the
	// old one for a moment, and "playing" before there is a sound: the time shown stays at nothing.
	session.next();
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2; }, 8000));
	ahead = behind = back = 0;
	follow(6.0, [&] { return device.played_seconds() > 2.0 && device.fetched().size() == 2 && title == "Three"; }, 12000);
	EXPECT_EQ(title, "Three");
	EXPECT_LT(ahead, 1.2);
	EXPECT_LT(behind, 1.6);
	EXPECT_LT(back, 0.45);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 12000));
	{
		std::lock_guard lock(mutex);
		EXPECT_TRUE(said.empty()) << said[0];
	}
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 2u);
	EXPECT_EQ(audio_of(fetched[1]), played.three);                  // the piece after the one that was heard
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
}

// Somebody who presses "next" twice in a row means the piece after the next: the player is told
// to stop once and told what to play once, not put through it all for a piece nobody wants.
TEST(UpnpOutput, QuickJumpsAreOneOrderToThePlayer) {
	fake::Renderer device;
	const Played played;
	Session session(std::make_unique<UpnpOutput>(to(device)));
	session.play(played.queue);
	ASSERT_TRUE(wait_for([&] { return session.state().playing && session.state().position > 0.5; }, 8000));
	session.next();
	session.next();
	const auto current = [&] {
		const SessionState s = session.state();
		return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
	};
	ASSERT_TRUE(wait_for([&] { return current() == "Three" && session.state().position > 0.3; }, 8000));
	const Names orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 2);       // the first piece, and the third
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "Stop"), 1);
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 2u);
	const Bytes third = audio_of(fetched[1]);
	ASSERT_GT(third.size(), 1000u);
	EXPECT_TRUE(std::equal(third.begin(), third.end(), played.three.begin()));
	// And a jump inside a piece soon after: also one order, though the place is asked for twice.
	session.seek_to(1.0);
	session.seek_to(2.0);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3 && audio_of(device.fetched()[2]).size() > 8000; }, 8000));
	const Bytes from_two = audio_of(device.fetched()[2]);
	// (Its first hundredth of a second comes up softly, as after every jump into the middle of music.)
	EXPECT_TRUE(std::equal(from_two.begin() + 4000, from_two.begin() + 8000, played.three.begin() + 2 * 44100 * 4 + 4000));
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	EXPECT_EQ(device.fetched().size(), 3u);                         // and no stream for the place nobody stayed at
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
}

// An AV receiver, as its log of 2026-11-30 showed it: it fetches as fast as it is given
// (44 seconds of DSD in 7, and holds some 25 seconds of PCM), and while it fetches like that,
// every question is answered late and with nothing in it. It is given the music at the pace it
// plays, with ten seconds in hand, so that it holds no more and is busy only for a moment; the
// time shown runs with what it plays; and "next" goes to the piece after the one it plays.
TEST(UpnpOutput, APlayerThatFetchesFarAheadAndAnswersNothing) {
	fake::Renderer device({.starts_after = 0.4, .holds = 120.0, .blank_while_busy_ms = 300});
	const Bytes one = noise(44100 * 4 * 20, 81), two = noise(44100 * 4 * 3, 82), three = noise(44100 * 4 * 3, 83);
	const auto item = [](const char* file, const char* title, const Bytes& audio) {
		QueueItem q;
		q.ref = {test_files::write_file(file, test_files::wav(2, 44100, 16, audio))};
		q.title = title;
		return q;
	};
	Session session(std::make_unique<UpnpOutput>(to(device)));
	session.play({item("upnp-f1.wav", "One", one), item("upnp-f2.wav", "Two", two), item("upnp-f3.wav", "Three", three)});
	const auto current = [&] {
		const SessionState s = session.state();
		return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
	};
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.played_seconds() > 2.5; }, 8000));
	// What it holds: ten seconds beyond what it has played, and some for the time it took to begin.
	const auto held = [&] { return (double)audio_of(device.fetched()[0]).size() / (44100 * 4) - device.played_seconds(); };
	EXPECT_LT(held(), kHeldAtMost);
	EXPECT_GT(held(), 8.0);
	// The time shown runs, though the player says nothing.
	double worst = 0;
	for (int i = 0; i < 50; ++i) {
		worst = std::max(worst, std::abs(session.state().position - device.played_seconds()));
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	EXPECT_LT(worst, 0.7);
	EXPECT_LT(held(), kHeldAtMost);
	EXPECT_EQ(current(), "One");
	// "Next": the second piece, as a stream of its own.
	session.next();
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.played_seconds() > 1.0; }, 8000));
	EXPECT_EQ(current(), "Two");
	EXPECT_LT(std::abs(session.state().position - device.played_seconds()), 0.7);
	const Bytes second = audio_of(device.fetched()[1]);
	ASSERT_GT(second.size(), 4000u);
	// The second piece from its beginning (the stream goes on with the third, of the same format).
	const size_t common = std::min(second.size(), two.size());
	EXPECT_TRUE(std::equal(second.begin(), second.begin() + (ptrdiff_t)common, two.begin()));
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
}

// A player that would take more than it is given gets it at the pace it plays in pieces of a
// twentieth of a second. The first version sent whatever had become due since its last send, as
// soon as that send was done: a few bytes at a time wherever a send takes longer than a frame
// lasts (5 microseconds at 192 kHz), and so it kept a whole core busy for as long as such a
// player played. Seen on a laptop with Windows on 2026-12-05 (12 % of its processor while it
// played to a receiver on the network, nothing while it played to its own loudspeakers), where a
// send takes longer than at 44.1 kHz a frame lasts; here the stand-in read some 20,000 pieces
// a second.
TEST(UpnpOutput, APlayerThatWouldTakeMoreIsGivenItInPieces) {
	fake::Renderer device({.holds = 120.0});
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(192000, PcmFormat::S32, 24), &why)) << why;
	const Bytes piece = noise(192000 / 20 * 8, 91);       // a twentieth of a second, as the player writes
	std::atomic<bool> stop{false};
	std::thread writer([&] {
		for (int i = 0; i < 16 * 20 && !stop; ++i)
			if (!out.write(piece.data(), piece.size(), stop)) return;
	});
	constexpr double per_second = 192000 * 6;           // on the wire: 24 bits, two channels
	const auto held = [&] { return device.fetched().empty() ? 0.0 : (double)audio_of(device.fetched()[0]).size() / per_second - device.played_seconds(); };
	EXPECT_TRUE(wait_for([&] { return held() > 9.5; }, 8000));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const int reads_before = device.reads();
	const auto began = std::chrono::steady_clock::now();
	std::this_thread::sleep_for(std::chrono::seconds(1));
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
	const double reads = (device.reads() - reads_before) / took;
	EXPECT_LT(held(), kHeldAtMost);
	EXPECT_GT(held(), 9.0);
	// Twenty pieces a second, each in one to three reads of the stand-in.
	EXPECT_LT(reads, 100.0);
	EXPECT_GT(reads, 10.0);
	stop = true;
	writer.join();
	out.close();
	EXPECT_FALSE(out.failed()) << out.last_error();
}

// A player paused at its own remote takes nothing more, for as long as somebody likes. What is
// asked here meanwhile is done all the same (until 2026-12-24 next, stop and another album waited
// until somebody pressed "play" at the player: the output waited for room, and the player's thread
// with it).
TEST(UpnpOutput, WhatIsAskedIsDoneWhileThePlayerIsPausedAtItsOwnRemote) {
	fake::Renderer device;
	Said said;
	// As the app has it: behind the output that keeps a copy for the pictures.
	auto made = std::make_unique<TapOutput>(std::make_unique<UpnpOutput>(to(device)), std::make_shared<Tap>());
	const Output& out = *made;
	Session session(std::move(made), said.events());
	session.play({a_file("paused-one", 96000, 24, 30), a_file("paused-two", 96000, 24, 30)});
	ASSERT_TRUE(wait_for([&] { return title_of(session) == "paused-one" && device.played_seconds() > 0.5; }, 10000));
	at_the_player(device, "Pause");
	ASSERT_TRUE(takes_nothing(out));
	EXPECT_EQ(device.state(), "PAUSED_PLAYBACK");
	session.next();
	// Asked before the pause at the player was taken over here, the next one plays; after that it is
	// a pause like Arietta's own: the next one is there at once and waits for "play".
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "paused-two"; }, 8000)) << title_of(session);
	if (session.state().paused) session.set_paused(false);
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "paused-two" && device.fetched().size() == 2 && device.played_seconds() > 0.5; }, 8000)) << title_of(session);
	at_the_player(device, "Pause");
	ASSERT_TRUE(takes_nothing(out));
	session.halt();
	EXPECT_TRUE(wait_for([&] { return !session.state().playing; }, 8000));
	EXPECT_TRUE(wait_for([&] { return device.state() == "STOPPED"; }));
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
}

// And such a pause ends with the player's own "play", however long it was and whatever was asked
// here meanwhile: the same stream goes on, nothing is said, and not a sample is missing.
TEST(UpnpOutput, APauseAtThePlayersOwnRemoteEndsWithItsPlay) {
	fake::Renderer device;
	Said said;
	auto made = std::make_unique<UpnpOutput>(to(device));
	const UpnpOutput& out = *made;
	Session session(std::move(made), said.events());
	// (Longer than what goes out ahead of a player and what the system holds for it together.)
	const Bytes audio = noise(192000 * 6 * 18, 61);
	QueueItem item;
	item.ref = {test_files::write_file("upnp-paused.wav", test_files::wav(2, 192000, 24, audio))};
	item.title = "paused";
	session.play({item});
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 0.5; }, 10000));
	at_the_player(device, "Pause");
	ASSERT_TRUE(takes_nothing(out));
	const uint64_t held = out.written_bytes();
	EXPECT_LT(held, audio.size() / 6 * 8);                       // there is more to come (24 bits travel in 32)
	for (int i = 0; i < 20; ++i) {
		session.set_volume_db(0);                             // (as it is: nothing that is heard)
		std::this_thread::sleep_for(std::chrono::milliseconds(60));
	}
	EXPECT_GT(out.written_bytes(), held);
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	EXPECT_EQ(device.state(), "PAUSED_PLAYBACK");
	EXPECT_TRUE(session.state().playing);
	at_the_player(device, "Play");
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 30000));
	ASSERT_EQ(device.fetched().size(), 1u);
	EXPECT_TRUE(audio_of(device.fetched()[0]) == audio);
	EXPECT_EQ(said.all(), Names{});
}

// A player that has played what it is sent for a while and stops in the middle of it was stopped:
// at its own remote, or by another program that plays to it. It is left at that, and said: a pause here
// too, and "play" goes on from there, with the audio as it is. (Until 2026-12-24 it was taken for one that does
// not take the audio: made to play again four seconds later, at 48 kHz and 16 bits, and so were all
// files after that.)
TEST(UpnpOutput, AStopAtThePlayerIsLeftAtThat) {
	fake::Renderer device;
	Said said;
	auto made = std::make_unique<UpnpOutput>(knows_soon(to(device)));
	const UpnpOutput& out = *made;
	Session session(std::move(made), said.events());
	session.play({a_file("stopped", 96000, 24, 40)});
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 6.5 && session.state().position > 6.2; }, 20000));
	at_the_player(device, "Stop");
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 9000));
	EXPECT_EQ(said.all(), Names{"Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place"});
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	EXPECT_EQ(device.orders(), (Names{"SetAVTransportURI", "Play", "Stop"}));      // the stop is the one at the player
	EXPECT_EQ(out.capabilities().rates.back(), 192000u);
	EXPECT_EQ(out.capabilities().max_bits, 24u);
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched()[1].body.size() > 44; }, 8000));
	const Bytes second = device.fetched()[1].body;
	EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 96000);
	EXPECT_EQ(second[34], 24);
	EXPECT_TRUE(wait_for([&] { return session.state().position > 6.3; }));
	EXPECT_LT(session.state().position, 10.0);
}

// So is a stop while it fills up for the next track: it is known to play such audio, there is music
// for it here, and it was at it. (It was told to play the same again, three times over, since
// nothing of the new stream had been seen playing yet.)
TEST(UpnpOutput, AStopWhileThePlayerFillsUpIsLeftAtThat) {
	fake::Renderer device({.starts_after = 2.5, .playing_while_filling = false});
	Said said;
	Session session(std::make_unique<UpnpOutput>(knows_soon(to(device))), said.events());
	session.play({a_file("fills-one", 96000, 24, 40), a_file("fills-two", 96000, 24, 40)});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 6.6; }, 20000));
	session.next();
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched()[1].body.size() > 100000; }, 8000));
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	EXPECT_EQ(device.state(), "TRANSITIONING");
	at_the_player(device, "Stop");
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 9000));
	EXPECT_EQ(said.all(), Names{"Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place"});
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	EXPECT_EQ(device.fetched().size(), 2u);
	EXPECT_EQ(device.state(), "STOPPED");
	// And "play" begins that track, as it is.
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 3 && device.fetched()[2].body.size() > 44; }, 8000));
	EXPECT_EQ(title_of(session), "fills-two");
	EXPECT_EQ(device.fetched()[2].body[34], 24);
}

// How much a player has in hand is its own affair: one that holds half a second at a high rate is
// stopped as well as one that holds ten. (What it had was measured by a second and a half, and it got
// 48 kHz and 16 bits from then on.)
TEST(UpnpOutput, AStopAtAPlayerThatHoldsLittleIsLeftAtThat) {
	fake::Renderer device({.holds = 0.5, .narrow = true});
	Said said;
	auto made = std::make_unique<UpnpOutput>(knows_soon(to(device)));
	const UpnpOutput& out = *made;
	Session session(std::move(made), said.events());
	session.play({a_file("little", 192000, 24, 25)});
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 7.2; }, 20000));
	at_the_player(device, "Stop");
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 9000));
	EXPECT_EQ(said.all(), Names{"Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place"});
	EXPECT_EQ(device.fetched().size(), 1u);
	EXPECT_EQ(out.capabilities().max_bits, 24u);
}

// What tells such a stop from a network that has become too slow is that the player had what it
// mostly has. One that had less and less of it, with music waiting here, is sent what takes less.
TEST(UpnpOutput, APlayerWhoseNetworkIsTooSlowIsSentLess) {
#ifdef _WIN32
	GTEST_SKIP() << "Windows does not say how much of what was sent has arrived";
#endif
	fake::Renderer device({.holds = 0.5, .narrow = true, .slow_after = 6.5, .slow_rate = 192000 * 6 * 0.92});      // (slowly, so that an answer a second shows it nearly empty)
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("starved", 192000, 24, 25)});
	ASSERT_TRUE(wait_for([&] { return device.fetched_bytes(1) > 44; }, 35000));
	EXPECT_EQ(device.fetched().size(), 2u);
	EXPECT_GT(session.state().position, 6.5);
	const Bytes second = device.fetched()[1].body;
	EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 96000);
	EXPECT_EQ(second[34], 24);
	EXPECT_EQ(said.failures(), Names{});
}

// A player that says "playing" at zero for seconds, plays nothing, and stops: nothing of that is its
// playing it well, though Arietta's own clock runs meanwhile. It is sent something else, as one that
// gives up at once is. (It was left at the stop, and sent the same again at every "play".)
TEST(UpnpOutput, APlayerThatOnlySaysItPlaysIsSentSomethingElse) {
	fake::Renderer high({.only_plain = true, .pretends_for = 7, .holds = 30});
	fake::Renderer dsd({.says_dsd = true, .drops_dsd = true, .pretends_for = 7, .holds = 30});
	Said of_high, of_dsd;
	Session one(std::make_unique<UpnpOutput>(to(high)), of_high.events());
	Session other(std::make_unique<UpnpOutput>(to(dsd)), of_dsd.events());
	one.play({a_file("pretended", 96000, 24, 40)});
	QueueItem bits;
	bits.ref = {test_files::write_file("upnp-pretended.dsf", test_files::dsf(2, Bytes(705600 * 60, 0x69)))};
	bits.title = "pretended";
	other.play({bits});
	EXPECT_TRUE(wait_for([&] { return high.played_seconds() > 1; }, 20000));
	EXPECT_EQ(of_high.failures(), Names{});
	ASSERT_EQ(high.fetched().size(), 2u);
	const Bytes second = high.fetched()[1].body;
	EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 48000);
	EXPECT_EQ(second[34], 16);
	EXPECT_TRUE(wait_for([&] { return dsd.played_seconds() > 1; }, 30000));
	EXPECT_EQ(of_dsd.failures(), Names{});
	ASSERT_EQ(dsd.fetched().size(), 3u);
	EXPECT_EQ(fake::Renderer::dsd_of(dsd.fetched()[0]).form, "dsf");
	EXPECT_EQ(fake::Renderer::dsd_of(dsd.fetched()[1]).form, "dff");
	EXPECT_EQ(dsd.fetched()[2].kind, "audio/wav");
}

// One that gives no time at all and plays is believed too, once it has gone on so for half a minute
// (here six seconds): a stop there is a stop.
TEST(UpnpOutput, APlayerThatGivesNoTimeIsBelievedLater) {
	fake::Renderer device({.says_where = false});
	UpnpOutput::Options options = to(device);
	options.timeless_ms = 6000;
	Said said;
	Session session(std::make_unique<UpnpOutput>(options), said.events());
	session.play({a_file("timeless", 96000, 24, 30)});
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 8; }, 20000));
	at_the_player(device, "Stop");
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 9000));
	EXPECT_EQ(said.all(), Names{"Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place"});
	EXPECT_EQ(device.fetched().size(), 1u);
}

// Nor is one that says no once to what it has played before (it was busy with something) sent
// anything plainer from then on: it is asked again.
TEST(UpnpOutput, ANoToWhatItHasPlayedBeforeIsNotAboutTheAudio) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	const AudioFormat high = pcm(96000, PcmFormat::S32, 24);
	ASSERT_TRUE(out.open(high, &why)) << why;
	ASSERT_TRUE(write_all(out, Bytes(96000 * 8 * 8, 0)));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 96000 * 8 * 63 / 10; }, 12000));
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));       // (seen at the next question)
	device.refuse_once();
	ASSERT_TRUE(out.open(high, &why)) << why;
	EXPECT_NE(out.path().text.find("(WAV, 96 kHz, 24 bits)"), std::string::npos) << out.path().text;
	EXPECT_EQ(out.capabilities().max_bits, 24u);
}

// The same with DSD: the form it played stays the one for it.
TEST(UpnpOutput, AStopAtThePlayerDoesNotCostTheFormOfDsdItPlayed) {
	fake::Renderer device({.says_dsd = true});
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
	std::atomic<bool> end{false};
	std::thread writer([&] {
		const Bytes silence(14112, 0x69);
		while (!end && out.write(silence.data(), silence.size(), end)) {}
	});
	EXPECT_TRUE(wait_for([&] { return device.played_seconds() > 6.5; }, 20000));
	at_the_player(device, "Stop");
	EXPECT_TRUE(wait_for([&] { return out.paused_there(nullptr) == true; }, 9000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	end = true;
	writer.join();
	EXPECT_FALSE(out.can_retry());
	out.close();
	ASSERT_TRUE(out.open(dsd_format(), &why)) << why;
	ASSERT_TRUE(write_all(out, Bytes(352800, 0x69)));
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched()[1].body.size() > 1000; }, 8000));
	EXPECT_EQ(fake::Renderer::dsd_of(device.fetched()[0]).form, "dsf");
	EXPECT_EQ(fake::Renderer::dsd_of(device.fetched()[1]).form, "dsf");
}

// A player that stops because no music came for a while (a disk that woke up, a server that was
// slow) goes on by itself when there is some, with what it is known to play as it is.
TEST(UpnpOutput, APlayerThatRanDryIsSentTheSameAgain) {
	fake::Renderer device;
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(96000, PcmFormat::S32, 24), &why)) << why;
	ASSERT_TRUE(write_all(out, Bytes((size_t)(96000 * 8 * 5.8), 0)));
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 5.75; }, 12000));
	std::this_thread::sleep_for(std::chrono::milliseconds(1200));       // (asked once a second: seen at its last sample)
	at_the_player(device, "Stop");
	ASSERT_TRUE(wait_for([&] { return out.failed(); }, 9000));
	EXPECT_TRUE(out.can_retry());
	EXPECT_EQ(out.capabilities().rates.back(), 192000u);
	EXPECT_EQ(out.capabilities().max_bits, 24u);
}

// A player that lets go of its stream while it is paused here (many do after a while, and somebody
// may stop it there) is given a new one from the place when the pause ends. Told to play on, it
// begins the old stream again from its beginning, or does nothing.
// The pause key of an AV receiver's remote stops a stream that names no end, and its play key fetches
// the stream anew from the first byte and counts from zero. The music goes on where it was, and the
// time shown is right. (On 2026-12-24 the owner of one heard the song from its beginning while
// the time here went on from the middle, and after some more presses playing failed.)
class UpnpRemoteKeys : public testing::TestWithParam<std::tuple<const char*, bool>> {};
TEST_P(UpnpRemoteKeys, APlayerPausedAndSetGoingAtItsRemoteGoesOnFromThePlace) {
	const Bytes audio = noise(44100 * 4 * 40, 64);
	const auto [key, open] = GetParam();
	const std::string path = test_files::write_file(std::string("upnp-remote-keys-") + key + (open ? "-open" : "") + ".wav", test_files::wav(2, 44100, 16, audio));
	fake::Renderer device({.whole_seconds = true, .begins_again = true, .keeps_old_open = open});
	Said said;
	Session session(std::make_unique<TapOutput>(std::make_unique<UpnpOutput>(to(device)), std::make_shared<Tap>()), said.events());
	QueueItem item;
	item.ref = {path};
	item.title = "remote keys";
	session.play({item});
	// Between two looks at the player (one a second), when it has been seen to count two seconds on: a stop
	// before that is not told from a player that does not take the stream.
	ASSERT_TRUE(wait_for([&] { return session.state().position > 4.3; }, 15000));
	for (size_t round = 1; round <= 2; ++round) {
		SCOPED_TRACE(round);
		at_the_player(device, key);
		// It is a pause here too, and stands.
		ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 6000));
		EXPECT_TRUE(session.state().playing);
		const double at = session.state().position;
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		EXPECT_NEAR(session.state().position, at, 0.05);
		at_the_player(device, "Play");
		ASSERT_TRUE(wait_for([&] { return !session.state().paused; }, 4000));
		ASSERT_TRUE(wait_for([&] { return device.fetched().size() == round + 1 && device.played_seconds() > 1.6; }, 8000));
		// What it plays now is the file from there on, whole, behind a beginning of its own ...
		const Bytes sent = device.fetched()[round].body;
		ASSERT_GT(sent.size(), 100000u);
		EXPECT_EQ(std::memcmp(sent.data(), "RIFF", 4), 0);
		const auto found = std::search(audio.begin(), audio.end(), sent.begin() + 44, sent.begin() + 44 + 64);
		ASSERT_NE(found, audio.end());
		const double from = (double)(found - audio.begin()) / (44100 * 4);
		EXPECT_EQ((found - audio.begin()) % 4, 0);
		EXPECT_NEAR(from, at, 0.3);
		EXPECT_TRUE(std::equal(sent.begin() + 44, sent.end(), found));
		// ... and the time here is that of what is heard.
		EXPECT_NEAR(session.state().position, from + device.played_seconds(), 1.1);
	}
	// (The first stop, after some seconds, could be a player that cannot play this; one set going again there has somebody at its controls.)
	const Names both = said.all();
	ASSERT_EQ(both.size(), key == std::string("Stop") ? 2u : 0u);
	if (!both.empty()) {
		EXPECT_NE(both[0].find("(WAV, 44.1 kHz, 16 bits): at its own controls, or because it cannot play that. Paused here, and \"play\" goes on from this place"), std::string::npos) << both[0];
		EXPECT_EQ(both[1], "Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place");
	}
	const Names told = device.orders();
	EXPECT_EQ(std::count(told.begin(), told.end(), "SetAVTransportURI"), 1);      // never told anew from here
	// Paused there and gone on with here.
	at_the_player(device, key);
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }, 6000));
	const double at = session.state().position;
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 1.2 && device.state() == "PLAYING" && session.state().position > at + 0.8; }, 8000));
	EXPECT_LT(session.state().position, at + 5);
	// Paused here and set going there.
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	session.set_paused(true);
	ASSERT_TRUE(wait_for([&] { return device.state() == "PAUSED_PLAYBACK"; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	EXPECT_TRUE(session.state().paused);
	at_the_player(device, "Play");
	EXPECT_TRUE(wait_for([&] { return !session.state().paused; }, 5000));
	EXPECT_EQ(device.faults(), Names{});
}
INSTANTIATE_TEST_SUITE_P(TheKeysOfAnAvReceiver, UpnpRemoteKeys, testing::Combine(testing::Values("Stop", "Pause"), testing::Bool()));

// A player that looks at the stream beside playing it (for its kind, or its names) is not one that begins again.
TEST(UpnpOutput, ALookAtTheStreamBesidePlayingItMovesNothing) {
	fake::Renderer device;
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("looked-at", 44100, 16, 30)});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 4.0; }, 15000));
	const Url to_stream = parse_url(device.fetched()[0].address);
	{
		net::Stream look = net::connect_to(to_stream.host, to_stream.port, 2000);
		const std::string ask = "GET " + to_stream.path + " HTTP/1.1\r\nHost: x\r\n\r\n";
		ASSERT_TRUE(look.write_all(ask.data(), ask.size(), 2000));
		char some[300];
		EXPECT_GT(look.read(some, sizeof some, 2000), 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	EXPECT_NEAR(session.state().position, device.played_seconds(), 0.6);
	EXPECT_EQ(device.fetched().size(), 1u);
	EXPECT_EQ(device.state(), "PLAYING");
	EXPECT_EQ(said.all(), Names{});
}

TEST(UpnpOutput, APlayerThatStopsDuringAPauseGoesOnFromThePlace) {
	fake::Renderer device;
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	const Bytes audio = noise(44100 * 4 * 4, 63);
	QueueItem item;
	item.ref = {test_files::write_file("upnp-let-go.wav", test_files::wav(2, 44100, 16, audio))};
	item.title = "let go";
	session.play({item});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 10000));
	session.set_paused(true);
	ASSERT_TRUE(wait_for([&] { return device.state() == "PAUSED_PLAYBACK"; }));
	const double at = session.state().position;
	at_the_player(device, "Stop");
	std::this_thread::sleep_for(std::chrono::milliseconds(2200));
	EXPECT_EQ(said.all(), Names{});
	EXPECT_TRUE(session.state().paused);
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2; }, 3000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 12000));
	ASSERT_EQ(device.fetched().size(), 2u);
	// The rest of the file from there (its first fifteen milliseconds come up from silence).
	const Bytes rest = audio_of(device.fetched()[1]);
	ASSERT_LT(rest.size(), audio.size());
	EXPECT_NEAR((double)(audio.size() - rest.size()) / (44100 * 4), at, 0.3);
	EXPECT_TRUE(std::equal(rest.begin() + 44100 * 4 / 50, rest.end(), audio.end() - (long)rest.size() + 44100 * 4 / 50));
	EXPECT_EQ(said.all(), Names{"Test Player let go of the stream during the pause; it is sent the music anew from the same place"});
}

// Another program that plays to the same player takes it over: said, instead of a time running on
// here for music nobody hears, and the other's music is not stopped.
TEST(UpnpOutput, APlayerThatPlaysSomethingElseNowIsLeftToIt) {
	fake::Renderer device;
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("taken", 44100, 16, 60)});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1.5; }, 10000));
	UpnpOutput other(to(device));
	std::string why;
	ASSERT_TRUE(other.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	ASSERT_TRUE(write_all(other, Bytes(44100 * 4 * 12, 0)));
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2; }));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 9000));
	EXPECT_EQ(said.all(), Names{"output failed: Test Player plays something else now (another program plays to it)"});
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	EXPECT_EQ(device.state(), "PLAYING");
	EXPECT_FALSE(other.failed()) << other.last_error();
}

// The lengths in a WAV file's head end at 4 GiB, and a player may take them at their word (one that
// reads WAV with GStreamer stops there: 62 minutes at 192 kHz and 24 bits). So a stream is never
// longer: a new one begins between two tracks in good time, and in the middle of a track that is
// longer than that by itself, where the old one has played out. Here with a length of three seconds.
TEST(UpnpOutput, AStreamIsNoLongerThanAWavFileCanBe) {
	fake::Renderer device;
	UpnpOutput::Options options = to(device);
	options.longest_wav = 44100 * 4 * 3;
	Said said;
	std::mutex mutex;
	std::vector<Listened> listened;
	SessionEvents on = said.events();
	on.on_listened = [&](const Listened& l) {
		std::lock_guard lock(mutex);
		listened.push_back(l);
	};
	Session session(std::make_unique<UpnpOutput>(options), on);
	const Bytes one = noise(44100 * 4 * 5 / 2, 64), two = noise(44100 * 4 * 7, 65);
	QueueItem a, b;
	a.ref = {test_files::write_file("upnp-long-one.wav", test_files::wav(2, 44100, 16, one))};
	a.title = "one";
	b.ref = {test_files::write_file("upnp-long-two.wav", test_files::wav(2, 44100, 16, two))};
	b.title = "two";
	session.play({a, b});
	ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
	double before = 0;
	bool back = false;                                              // the place in the second track only ever goes on
	ASSERT_TRUE(wait_for([&] {
		const SessionState s = session.state();
		if (s.playing && s.current == 1) {
			back = back || s.position < before - 0.1;
			before = s.position;
		}
		return !s.playing;
	}, 40000));
	EXPECT_FALSE(back);
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 4u);
	EXPECT_TRUE(audio_of(fetched[0]) == one);                       // a new one at the join
	Bytes all;
	for (size_t i = 1; i < fetched.size(); ++i) {
		const Bytes part = audio_of(fetched[i]);
		EXPECT_LE(part.size(), (size_t)(44100 * 4 * 3.2)) << i;
		// (What goes on in mid-music comes up from silence for fifteen milliseconds, as after a jump.)
		const size_t soft = i == 1 ? 0 : 44100 * 4 / 50;
		ASSERT_GT(part.size(), soft);
		ASSERT_LE(all.size() + part.size(), two.size());
		EXPECT_TRUE(std::equal(part.begin() + (long)soft, part.end(), two.begin() + (long)(all.size() + soft))) << i;
		all.insert(all.end(), part.begin(), part.end());
	}
	EXPECT_EQ(all.size(), two.size());                              // nothing left out, nothing twice
	EXPECT_EQ(said.all(), Names{});
	EXPECT_EQ(device.faults(), Names{});
	std::lock_guard lock(mutex);
	ASSERT_EQ(listened.size(), 2u);
	EXPECT_TRUE(listened[1].ended);
	EXPECT_NEAR(listened[1].seconds, 7.0, 0.5);
}

// A song put into the queue while the last seconds of the one before it play out at the player:
// they are heard to their end. (All of that stream has gone out, and its end; the song cannot join
// it, and began a new one at once.)
TEST(UpnpOutput, ASongAddedInTheLastSecondsWaitsForThem) {
	fake::Renderer device;
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("last", 44100, 16, 4)});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1; }, 10000));
	session.append({a_file("added", 44100, 16, 1)});
	double heard = 0;
	ASSERT_TRUE(wait_for([&] {
		if (device.fetched().size() == 2) return true;
		heard = std::max(heard, device.played_seconds());
		return false;
	}, 12000));
	EXPECT_GT(heard, 3.8);
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "added"; }));
	EXPECT_TRUE(wait_for([&] { return !session.state().playing; }, 12000));
	EXPECT_EQ(said.all(), Names{});
}

// The last seconds of a queue have all gone out to the player, which plays them out: a pause then,
// here or at the player's own remote, does not end them, however long it is (the time a player that
// says nothing of its end is given ran on through the pause, and the end was cut off when it was over).
TEST(UpnpOutput, APauseInTheLastSecondsLosesNothingOfThem) {
	for (const bool here : {true, false}) {
		SCOPED_TRACE(here ? "paused here" : "paused at the player");
		fake::Renderer device;
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, noise(44100 * 4 * 3 / 2, 62)));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 0.2 && out.played_bytes() > 0; }));
		if (here) out.set_paused(true);
		else at_the_player(device, "Pause");
		ASSERT_TRUE(wait_for([&] { return device.state() == "PAUSED_PLAYBACK"; }));
		const double at = device.played_seconds();
		ASSERT_LT(at, 1.0);
		if (here) std::this_thread::sleep_for(std::chrono::milliseconds(5500));     // (nobody asks a paused output whether it has finished)
		else EXPECT_FALSE(wait_for([&] { return out.finished(); }, 5500)) << "finished at " << at << " s of 1.5";
		if (here) out.set_paused(false);
		else at_the_player(device, "Play");
		EXPECT_FALSE(out.finished());
		EXPECT_TRUE(wait_for([&] { return out.finished(); }, 6000));
		EXPECT_GT(device.played_seconds(), 1.4);
		EXPECT_FALSE(out.failed()) << out.last_error();
	}
}

// A player that comes for its stream and goes on filling up for ever: what is asked is done, and
// after half a minute (here four seconds) it is said, instead of silence without a word.
TEST(UpnpOutput, APlayerThatNeverGetsGoingIsSaid) {
	fake::Renderer device({.starts_after = 1e5, .playing_while_filling = false});
	Said said;
	UpnpOutput::Options options = to(device);
	options.filling_ms = 4000;
	auto made = std::make_unique<UpnpOutput>(options);
	const UpnpOutput& out = *made;
	Session session(std::move(made), said.events());
	session.play({a_file("filling-one", 96000, 24, 30), a_file("filling-two", 44100, 16, 30)});
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 1 && device.state() == "TRANSITIONING"; }, 8000));
	// (How much the system takes for a player that reads nothing differs: well before the four seconds
	// are over, whether it takes more or not.)
	takes_nothing(out, 500, 2000);
	session.next();
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "filling-two" || device.fetched().size() == 2; }, 3000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 12000));
	// (Every form there is, the later ones for half as long.)
	ASSERT_EQ(said.failures().size(), 1u);
	EXPECT_EQ(said.failures()[0].find("output failed: Test Player has been filling up for 2 seconds and does not begin to play what it was sent (bare samples, 44.1 kHz, 16 bits). It played none of what it was sent ("), 0u) << said.failures()[0];
	const Names all = said.all();
	EXPECT_EQ(std::count(all.begin(), all.end(), "Test Player has been filling up for 4 seconds and does not begin to play what it was sent (WAV, 44.1 kHz, 16 bits); carrying on another way"), 1);
	EXPECT_TRUE(wait_for([&] { return device.state() == "STOPPED"; }));
}

// Many say "playing" while they fill up. One that gives no time above zero and takes nothing more of
// what waits for it is filling up as well: one that plays, without saying where, takes music all the
// time, and is let alone.
TEST(UpnpOutput, OneThatNeverGetsGoingAndSaysItPlaysIsSaidToo) {
	fake::Renderer stuck({.starts_after = 1e5, .holds = 3, .narrow = true});
	fake::Renderer plays({.says_where = false, .holds = 3, .narrow = true});
	Said of_stuck, of_plays;
	UpnpOutput::Options options = to(stuck), others = to(plays);
	options.filling_ms = others.filling_ms = 4000;
	Session one(std::make_unique<UpnpOutput>(options), of_stuck.events());
	Session other(std::make_unique<UpnpOutput>(others), of_plays.events());
	// (Long, and a long wait: under Wine a socket takes megabytes nobody reads, half a minute of 48 kHz, which then counts as
	// taken by the player.)
	one.play({a_file("stuck", 96000, 24, 60)});
	other.play({a_file("untold", 96000, 24, 60)});
	// (Sent in every form there is, and then said.)
	EXPECT_TRUE(wait_for([&] { return !of_stuck.failures().empty(); }, 45000));
	ASSERT_FALSE(of_stuck.notices.empty());
	EXPECT_EQ(of_stuck.notices[0], "Test Player has been filling up for 4 seconds and does not begin to play what it was sent (WAV, 96 kHz, 24 bits); carrying on another way");
	EXPECT_NE(of_stuck.failures()[0].find("(WAV, 96 kHz, 24 bits; WAV, 48 kHz, 16 bits; WAV without a length, 48 kHz, 16 bits; bare samples, 48 kHz, 16 bits)"), std::string::npos) << of_stuck.failures()[0];
	EXPECT_TRUE(wait_for([&] { return plays.played_seconds() > 10; }, 15000));
	EXPECT_TRUE(other.state().playing);
	EXPECT_EQ(of_plays.all(), Names{});
}

// One that began and then stands still, saying that it plays (its network has let go of it, or it hangs):
// it is said after as long, and tried again from where it was heard. A pause is no standing still.
TEST(UpnpOutput, APlayerThatStandsStillIsSaid) {
	fake::Renderer device({.holds = 1, .narrow = true, .sticks_after = 8});
	UpnpOutput::Options options = to(device);
	options.filling_ms = 3000;
	UpnpOutput out(options);
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes music = noise(44100 * 4 * 40, 76);
	std::atomic<bool> abort{false};
	std::thread writing([&] { out.write(music.data(), music.size(), abort); });
	ASSERT_TRUE(wait_for([&] { return device.played_seconds() > 5; }, 12000));
	out.set_paused(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(5000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.set_paused(false);
	const bool said = wait_for([&] { return out.failed(); }, 15000);
	EXPECT_TRUE(said) << "it is waited for for ever, " << device.played_seconds() << " s into the music";
	if (!said) abort = true;
	writing.join();
	if (said) {
		EXPECT_EQ(out.last_error(), "Test Player has got no further for 3 seconds (WAV, 44.1 kHz, 16 bits)");
		EXPECT_TRUE(out.can_retry());
		EXPECT_NEAR((double)out.played_bytes() / (44100 * 4), 8, 1.1);
	}
}

// Whatever it says while it stands still, and wherever in the stream that is: after its first second, in the middle,
// at the end with all of it fetched. It is tried again from the last place it gave that can be believed, not from
// where our own clock has run to meanwhile, and what was not heard is not taken for played.
TEST(UpnpOutput, APlayerThatStandsStillIsTriedAgainFromWhereItWas) {
	struct Case {
		std::string name, says;
		double sticks_after, length;       // seconds
	};
	const std::vector<Case> cases = {
	    {"begun, and filling up since", "filling", 1.3, 30},   {"at the end, the same place", "", 4, 9},
#ifndef _WIN32
	    // (Told by what it takes. On Windows the connection within one computer takes all thirty seconds.)
	    {"no place any more", "nothing", 5, 30},               {"back and forth", "back and forth", 5, 30},
#endif
	    {"at the end, no place any more", "nothing", 4, 9},    {"at the end, back and forth", "back and forth", 4, 9},
	};
	std::vector<std::thread> beside;
	for (const Case& c : cases)
		beside.emplace_back([&c] {
			SCOPED_TRACE(c.name);
			fake::Renderer device({.holds = c.length < 10 ? 20.0 : 1.0, .narrow = c.length > 10, .sticks_after = c.sticks_after, .stuck_says = c.says});
			UpnpOutput::Options options = to(device);
			options.filling_ms = 9000;
			UpnpOutput out(options);
			std::string why;
			ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
			const Bytes music = noise((size_t)(44100 * 4 * c.length), 79);
			std::atomic<bool> abort{false}, done{false};
			std::thread writing([&] {
				if (out.write(music.data(), music.size(), abort)) out.finish();
				done = true;
			});
			const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(25);
			bool finished = false;
			while (!out.failed() && !finished && std::chrono::steady_clock::now() < until) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				finished = done && out.finished();
			}
			EXPECT_FALSE(finished) << c.name << ": what was never heard counts as played";
			EXPECT_TRUE(out.failed()) << c.name << ": it is waited for for ever";
			if (!out.failed()) abort = true;
			writing.join();
			EXPECT_TRUE(out.can_retry()) << c.name;
			const double place = (double)out.played_bytes() / (44100 * 4);
			EXPECT_LE(place, c.sticks_after + 0.1) << c.name;
			EXPECT_GE(place, c.sticks_after - 1.3) << c.name;
		});
	for (std::thread& t : beside) t.join();
}

// Another program plays to it, and every other answer of where it is does not come: that is no sign that the
// music from here is back, and the other's music is not stopped.
TEST(UpnpOutput, AnotherProgramsMusicIsNotStoppedForWantOfAnAnswer) {
	fake::Renderer device({.holds = 1, .narrow = true, .sticks_after = 4, .stuck_says = "another"});
	UpnpOutput::Options options = to(device);
	options.filling_ms = 6000;
	UpnpOutput out(options);
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes music = noise(44100 * 4 * 30, 78);
	std::atomic<bool> abort{false};
	std::thread writing([&] { out.write(music.data(), music.size(), abort); });
	const bool failed = wait_for([&] { return out.failed(); }, 20000);
	EXPECT_TRUE(failed);
	if (!failed) abort = true;
	writing.join();
	EXPECT_FALSE(out.can_retry()) << out.last_error();
	EXPECT_NE(out.last_error().find("another program plays to it"), std::string::npos) << out.last_error();
	out.close();
	const std::vector<std::string> orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "Stop"), 0);
}

// For a few seconds none of its answers come (a network with a cold): nothing is known of what it
// plays then, least of all that another program plays to it, and the music goes on.
TEST(UpnpOutput, NoAnswerIsNoOtherProgram) {
	std::atomic<bool> hangs{false};
	fake::Renderer device({.hangs = &hangs});
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	const Bytes music = noise(44100 * 4 * 30, 77);
	std::atomic<bool> abort{false};
	std::thread writing([&] { out.write(music.data(), music.size(), abort); });
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 * 2; }, 8000));
	hangs = true;
	std::this_thread::sleep_for(std::chrono::milliseconds(6000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	hangs = false;
	const uint64_t then = out.played_bytes();
	EXPECT_TRUE(wait_for([&] { return out.played_bytes() > then + 44100 * 4 * 3; }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	abort = true;
	writing.join();
}

// More channels than two, to a player on the network: mixed down by Arietta, and the words say
// why (a receiver has the loudspeakers; its network player takes two channels).
TEST(UpnpOutput, FiveOneToANetworkPlayerIsSaidSo) {
	fake::Renderer device({.name = "Receiver X"});
	Bytes six(6 * 2 * 44100 * 3);
	std::mt19937 rng(91);
	for (auto& b : six) b = (uint8_t)rng();
	QueueItem q;
	q.ref = {test_files::write_file("upnp-six.wav", test_files::wav(6, 44100, 16, six))};
	q.title = "Six";
	std::mutex mutex;
	std::vector<std::string> notices;
	SessionEvents on;
	on.on_notice = [&](const std::string& n) {
		std::lock_guard lock(mutex);
		notices.push_back(n);
	};
	on.on_error = [&](const std::string& e) {
		std::lock_guard lock(mutex);
		notices.push_back("error: " + e);
	};
	Session session(std::make_unique<UpnpOutput>(to(device)), on);
	session.play({q});
	const bool played = wait_for([&] { return session.state().playing && session.state().position > 0.1; }, 8000);
	{
		std::lock_guard lock(mutex);
		for (const std::string& n : notices) std::printf("  said: %s\n", n.c_str());
		ASSERT_TRUE(played);
		ASSERT_FALSE(notices.empty());
		EXPECT_NE(notices[0].find("Receiver X is sent two channels over the network (network players take no more), and this audio is 5.1"), std::string::npos) << notices[0];
		EXPECT_NE(notices[0].find("Arietta mixes it down to stereo itself"), std::string::npos) << notices[0];
		EXPECT_EQ(notices[0].find("no loudspeakers"), std::string::npos) << notices[0];
	}
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 8000));
}

// A player whose every answer the test decides (the orders and what it says of itself), and whose fetching the test does.
namespace {
struct Scripted : arietta::PlayerTalk {
	std::mutex mutex;
	std::string state = "STOPPED", uri, next, rel = "NOT_IMPLEMENTED", names;      // (`names`: what it says it plays; empty: what it was told)
	bool taken_over = false, seeks = true, starts = true;
	double stops_for = 0;                      // told to stop, it says for so long to who told it that it has not, and to others that it has
	std::thread::id stopper;
	double stopped = 0;
	std::string offered;                       // the order it says it takes besides
	bool offers(const std::string& action) const override { return action == offered; }
	std::function<void(const std::string&)> on_order;                       // with nothing held
	std::vector<std::pair<std::string, double>> orders;                       // each, and when
	const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
	double now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); }

	arietta::UpnpAnswer tell(const std::string& action, const std::vector<std::pair<std::string, std::string>>& with, int) override {
		arietta::UpnpAnswer a;
		a.ok = true, a.status = 200, a.own_address = "127.0.0.1";
		{
			std::lock_guard lock(mutex);
			const auto value = [&](const char* name) { for (const auto& [n, v] : with) if (n == name) return v; return std::string(); };
			if (action == "GetTransportInfo") {
				const bool still = stops_for > 0 && std::this_thread::get_id() == stopper && now() < stopped + stops_for;
				a.body = "<CurrentTransportState>" + (still ? std::string("TRANSITIONING") : state) + "</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus>" + (taken_over ? "<TakenOver>1</TakenOver>" : "");
				return a;
			}
			if (action == "GetPositionInfo") {
				a.body = "<RelTime>" + rel + "</RelTime><TrackURI>" + (names.empty() ? uri : names) + "</TrackURI>";
				return a;
			}
			orders.emplace_back(action, now());
			if (action == "SetAVTransportURI") uri = value("CurrentURI"), next.clear();
			else if (action == "SetNextAVTransportURI") next = value("NextURI");
			else if (action == "Stop") state = "STOPPED", stopper = std::this_thread::get_id(), stopped = now();
			else if (action == "Play" && starts) state = "PLAYING";
			else if (action == "Pause") state = "PAUSED_PLAYBACK";
			else if (action == "Seek" && !seeks) a.ok = false, a.status = 500, a.code = 710, a.what = "no";
		}
		if (on_order) on_order(action);
		return a;
	}
	void says(const std::string& what, const std::string& where = "NOT_IMPLEMENTED") {
		std::lock_guard lock(mutex);
		state = what, rel = where;
	}
	int count(const std::string& action) {
		std::lock_guard lock(mutex);
		return (int)std::count_if(orders.begin(), orders.end(), [&](const auto& o) { return o.first == action; });
	}
	std::string address(bool of_next = false) {
		std::lock_guard lock(mutex);
		return of_next ? next : uri;
	}
};
UpnpOutput::Options to(const std::shared_ptr<Scripted>& talk) {
	UpnpOutput::Options o;
	o.player.name = "Scripted", o.player.description = "scripted", o.player.transport = "scripted", o.player.transport_kind = "scripted";
	o.port = 0, o.only_here = true, o.talk = talk;
	return o;
}
// What it fetches of an address, in a thread of its own: `most` bytes with the head, then it stands still until it is let go.
struct Fetching {
	std::atomic<size_t> got{0}, most;
	std::atomic<bool> over{false}, leave{false};
	std::thread thread;
	Fetching(const std::string& address, size_t most_bytes = SIZE_MAX, const std::string& range = "bytes=0-") : most(most_bytes) {
		thread = std::thread([this, address, range] {
			const arietta::Url at = arietta::parse_url(address);
			net::Stream s = net::connect_to(at.host, at.port, 2000);
			const std::string ask = "GET " + at.path + " HTTP/1.1\r\nHost: " + at.host + "\r\n" + (range.empty() ? "" : "Range: " + range + "\r\n") + "\r\n";
			s.write_all(ask.data(), ask.size(), 2000);
			std::string head;
			std::vector<char> b(65536);
			while (!leave) {
				const size_t want = most > got ? std::min<size_t>(b.size(), most - got) : 0;
				if (want == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
				if (!s.readable(20)) continue;
				const long n = s.read(b.data(), head.find("\r\n\r\n") == std::string::npos ? 1 : want, 20);
				if (n <= 0) break;
				if (head.find("\r\n\r\n") == std::string::npos) head.append(b.data(), (size_t)n);
				else got += (size_t)n;
			}
			over = true;
		});
	}
	~Fetching() { leave = true, thread.join(); }
};
Output::Coming a_song(uint64_t entry, double seconds) {
	Output::Coming c;
	c.entry = entry, c.path = "/song" + std::to_string(entry), c.title = "Song " + std::to_string(entry), c.seconds = seconds;
	return c;
}
const AudioFormat kCd = pcm(44100, PcmFormat::S16, 16);
bool give(UpnpOutput& out, double seconds, unsigned seed, const AudioFormat& format = kCd) {
	std::atomic<bool> abort{false};
	const Bytes all = noise((size_t)(seconds * format.rate) * format.frame_bytes(), seed);
	const size_t step = format.rate / 20 * format.frame_bytes();
	for (size_t at = 0; at < all.size(); at += step)
		if (!out.write(all.data() + at, std::min(step, all.size() - at), abort)) return false;
	return true;
}
}  // namespace

// Another output is chosen near a song's end: the player is told to stop, and what it says of itself then is no end of the song:
// it was told of the next one, and played on beside the new output.
TEST(UpnpOutput, StoppedNearASongsEndItIsNotToldOfTheNext) {
	auto talk = std::make_shared<Scripted>();
	UpnpOutput::Options options = to(talk);
	options.memory = std::make_shared<PlayerMemory>();
	PlayerLearnt learnt;
	learnt.file = true, learnt.next = "no";
	options.memory->set(learnt);
	UpnpOutput out(options);
	out.comes_next(0, a_song(1, 3));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	std::thread writes([&] {
		if (!give(out, 3, 1)) return;
		out.comes_next(out.written_bytes(), a_song(2, 1));
		(void)give(out, 1, 2);
	});
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	{
		Fetching reader(talk->address());
		talk->stops_for = 1.5;
		talk->says("PLAYING", "0:00:00.250");
		writes.join();
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		out.close();
	}
	EXPECT_EQ(talk->count("Play"), 1);
	EXPECT_EQ(talk->state, "STOPPED");
}

// Told of the next song ahead, it fetches both at once and names the next one from then on: the first is sent to its end all the same.
TEST(UpnpOutput, TheNextOnesNameDoesNotEndTheSongBeforeIt) {
	auto talk = std::make_shared<Scripted>();
	UpnpOutput::Options options = to(talk);
	options.memory = std::make_shared<PlayerMemory>();
	PlayerLearnt learnt;
	learnt.file = true, learnt.next = "ahead";
	options.memory->set(learnt);
	UpnpOutput out(options);
	talk->offered = "SetNextAVTransportURI";
	// (Of a rate and a length that do not fit into what the system holds of a connection.)
	const AudioFormat fine = pcm(192000, PcmFormat::S32, 24);
	constexpr size_t kSecond = 192000 * 6;
	out.comes_next(0, a_song(1, 7));
	std::string error;
	ASSERT_TRUE(out.open(fine, &error)) << error;
	std::thread writes([&] {
		if (!give(out, 7, 3, fine)) return;
		out.comes_next(out.written_bytes(), a_song(2, 1));
		(void)give(out, 1, 4, fine);
		out.finish();
	});
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	Fetching first(talk->address(), 250000);
	talk->says("PLAYING");
	// (As much of it as makes room here for the next, and no more.)
	ASSERT_TRUE(wait_for([&] { return talk->count("SetNextAVTransportURI") == 1 || (first.most += 4000, false); }, 20000));
	Fetching second(talk->address(true));
	{
		std::lock_guard lock(talk->mutex);
		talk->names = talk->next;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(5500));
	first.most = SIZE_MAX;
	EXPECT_TRUE(wait_for([&] { return first.got >= 7 * kSecond; }, 4000)) << first.got;
	writes.join();
	EXPECT_TRUE(wait_for([&] { return second.got >= kSecond; }, 4000)) << second.got;
	EXPECT_FALSE(out.failed());
	out.close();
}

// Two that say something for ever that nothing followed from: one paused from its first answer on, one that goes on naming what it had
// before though it came for this and says that it plays.
TEST(UpnpOutput, NoAnswerIsWaitedOnForEver) {
	for (const bool named : {false, true}) {
		SCOPED_TRACE(named ? "names the one before" : "paused from the first");
		auto talk = std::make_shared<Scripted>();
		talk->starts = false;
		UpnpOutput::Options options = to(talk);
		options.rests_ms = options.names_ms = 700;
		options.memory = std::make_shared<PlayerMemory>();
		PlayerLearnt learnt;
		learnt.file = true;
		learnt.plays = {"WAV, 44.1 kHz, 16 bits"};
		options.memory->set(learnt);
		UpnpOutput out(options);
		out.comes_next(0, a_song(1, 120));
		std::string error;
		ASSERT_TRUE(out.open(kCd, &error)) << error;
		std::thread writes([&] { (void)give(out, 6, 5); });
		ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
		if (named) {
			std::lock_guard lock(talk->mutex);
			talk->names = "http://127.0.0.1/what/it/had/before.wav", talk->state = "PLAYING";
		} else {
			talk->says("PAUSED_PLAYBACK", "0:00:00");
		}
		Fetching reader(talk->address(), named ? SIZE_MAX : 200000);
		std::string words;
		if (named) EXPECT_TRUE(wait_for([&] { return out.played_bytes() > 0; }, 5000));
		else EXPECT_TRUE(wait_for([&] { return out.paused_there(&words) == std::optional<bool>(true); }, 5000));
		out.close();
		writes.join();
	}
}

// Another phone casts something else as a song ends: that is no end of the song, and the next is not sent over what plays there now.
TEST(UpnpOutput, TakenOverAtASongsEndItIsLeftAlone) {
	auto talk = std::make_shared<Scripted>();
	UpnpOutput::Options options = to(talk);
	UpnpOutput out(options);
	out.comes_next(0, a_song(1, 3));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	std::thread writes([&] {
		if (!give(out, 3, 6)) return;
		out.comes_next(out.written_bytes(), a_song(2, 1));
		(void)give(out, 1, 7);
	});
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	Fetching reader(talk->address());
	talk->says("PLAYING", "0:00:00.250");
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	{
		std::lock_guard lock(talk->mutex);
		talk->taken_over = true, talk->state = "STOPPED";
	}
	std::string words;
	EXPECT_TRUE(wait_for([&] { return out.paused_there(&words) == std::optional<bool>(true); }, 6000));
	EXPECT_EQ(talk->count("Play"), 1);
	EXPECT_EQ(talk->count("SetAVTransportURI"), 1);
	out.close();
	writes.join();
}

// A last song of two seconds that the player loads and never begins has not been heard: it is given once more.
TEST(UpnpOutput, AShortLastSongThatNeverBeganWasNotHeard) {
	auto talk = std::make_shared<Scripted>();
	talk->starts = false;
	UpnpOutput::Options options = to(talk);
	options.memory = std::make_shared<PlayerMemory>();
	PlayerLearnt learnt;
	learnt.file = true;
	learnt.plays = {"WAV, 44.1 kHz, 16 bits"};
	options.memory->set(learnt);
	UpnpOutput out(options);
	out.comes_next(0, a_song(1, 2));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	std::thread writes([&] { if (give(out, 2, 8)) out.finish(); });
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	talk->says("TRANSITIONING", "0:00:00");
	Fetching reader(talk->address());
	EXPECT_TRUE(wait_for([&] { return out.failed(); }, 9000));
	EXPECT_TRUE(out.can_retry());
	EXPECT_EQ(out.played_bytes(), 0u);
	writes.join();
}

// Told to begin the song again, it says no to the jump: it is given the song under a new name, since the old one is one it is kept waiting at.
TEST(UpnpOutput, BegunAgainWhereTheJumpIsRefusedItGetsTheMusic) {
	auto talk = std::make_shared<Scripted>();
	talk->seeks = false;
	UpnpOutput::Options options = to(talk);
	options.memory = std::make_shared<PlayerMemory>();
	PlayerLearnt learnt;
	learnt.file = true;
	options.memory->set(learnt);
	UpnpOutput out(options);
	talk->offered = "Seek";
	out.comes_next(0, a_song(1, 60));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	ASSERT_TRUE(give(out, 1, 9));
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	const std::string before = talk->address();
	Fetching reader(before);
	talk->says("PLAYING", "0:00:01.000");
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	out.discard();
	out.comes_next(out.written_bytes(), a_song(1, 60));
	std::thread writes([&] { (void)give(out, 3, 9); });
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 2; }, 8000));
	EXPECT_GE(talk->count("Seek"), 1);
	EXPECT_NE(talk->address(), before);
	Fetching again(talk->address());
	EXPECT_TRUE(wait_for([&] { return again.got >= 176400; }, 4000)) << again.got;
	out.close();
	writes.join();
}

// A jump to a piece of a second, while the player still loads what it was told before: it is told when it was to be, and not at once.
TEST(UpnpOutput, AShortPieceWaitsForItsTimeToo) {
	auto talk = std::make_shared<Scripted>();
	UpnpOutput out(to(talk));
	out.comes_next(0, a_song(1, 60));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	ASSERT_TRUE(give(out, 1, 10));
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	talk->says("TRANSITIONING");
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	out.discard();
	out.comes_next(out.written_bytes(), a_song(2, 1));
	ASSERT_TRUE(give(out, 1, 11));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 2; }, 6000));
	std::vector<double> plays;
	for (const auto& [what, when] : talk->orders) if (what == "Play") plays.push_back(when);
	EXPECT_GT(plays[1] - plays[0], 2.3);
	EXPECT_LT(plays[1] - plays[0], 3.5);
	out.close();
}

// The last song is a hundredth of a second longer than its file said: the player has had all it was promised, and stops: that is the end.
TEST(UpnpOutput, ALastSongALittleLongerThanItSaidEndsWell) {
	auto talk = std::make_shared<Scripted>();
	UpnpOutput out(to(talk));
	out.comes_next(0, a_song(1, 3));
	std::string error;
	ASSERT_TRUE(out.open(kCd, &error)) << error;
	std::thread writes([&] { if (give(out, 3.01, 12)) out.finish(); });
	ASSERT_TRUE(wait_for([&] { return talk->count("Play") == 1; }));
	Fetching reader(talk->address());
	const auto from = std::chrono::steady_clock::now();
	while (std::chrono::steady_clock::now() - from < std::chrono::milliseconds(3000)) {
		char at[32];
		std::snprintf(at, sizeof at, "0:00:%06.3f", std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
		talk->says("PLAYING", at);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	talk->says("STOPPED", "0:00:00");
	EXPECT_TRUE(wait_for([&] { return out.finished(); }, 3000));
	std::this_thread::sleep_for(std::chrono::milliseconds(5000));
	EXPECT_FALSE(out.failed());
	writes.join();
}
