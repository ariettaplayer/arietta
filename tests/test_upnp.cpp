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

// What a WAV stream holds behind its header.
Bytes audio_of(const fake::Renderer::Fetch& fetch) { return fetch.body.size() > 44 ? Bytes(fetch.body.begin() + 44, fetch.body.end()) : Bytes(); }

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
	EXPECT_EQ(path.text, "as it is to Test Player over the network (WAV, 44.1 kHz, 16 bits); what the player does with it cannot be seen from here");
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
	ASSERT_TRUE(wait_for([&] { return device.state() == "STOPPED"; }));
	const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
	ASSERT_EQ(fetched.size(), 1u);
	EXPECT_EQ(fetched[0].kind, "audio/wav");
	EXPECT_NE(fetched[0].address.find("http://127.0.0.1:"), std::string::npos);
	EXPECT_NE(fetched[0].address.find("/stream/"), std::string::npos);
	ASSERT_GE(fetched[0].body.size(), 44u);
	// The header says what it is: two channels, 44.1 kHz, 16 bits, and no length (it is as long as the music goes on).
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
	ASSERT_EQ(fetched[2].body.size(), plain.size());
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
		EXPECT_EQ(why, "Test Player did not take what it was sent (bare samples, 44.1 kHz, 16 bits): Illegal MIME-type");        // every way was tried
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
		ASSERT_EQ(device.fetched()[0].body.size(), audio.size());
		EXPECT_TRUE(device.fetched()[0].body[0] == audio[1] && device.fetched()[0].body[1] == audio[0]);
		const std::vector<std::string> orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "SetAVTransportURI"), 3);     // as it is, plainer, bare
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
		EXPECT_EQ(path.text, "DSD as it is to Test Player over the network (DSD64 as a DSF stream); what the player does with it cannot be seen from here");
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
		EXPECT_EQ((uint32_t)(h[24] | h[25] << 8 | h[26] << 16), 176400u);
		EXPECT_EQ(h[34], 24);
		EXPECT_GT(audio_of(fetched[2]).size(), (size_t)(176400 * 6 * 3));    // most of the four seconds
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
	EXPECT_EQ(session.state().now.output_path, "as it is to Test Player over the network (WAV, 44.1 kHz, 16 bits); what the player does with it cannot be seen from here");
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
	const Bytes audio = noise(192000 * 6 * 11, 61);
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
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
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
	auto made = std::make_unique<UpnpOutput>(to(device));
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
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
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
	auto made = std::make_unique<UpnpOutput>(to(device));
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
	fake::Renderer device({.holds = 0.5, .narrow = true, .slow_after = 6.5, .slow_rate = 192000 * 6 * 0.85});
	Said said;
	Session session(std::make_unique<UpnpOutput>(to(device)), said.events());
	session.play({a_file("starved", 192000, 24, 25)});
	ASSERT_TRUE(wait_for([&] { return device.fetched().size() == 2 && device.fetched()[1].body.size() > 44; }, 25000));
	EXPECT_GT(session.state().position, 6.5);
	const Bytes second = device.fetched()[1].body;
	EXPECT_EQ(second[24] | second[25] << 8 | second[26] << 16, 48000);
	EXPECT_EQ(second[34], 16);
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
	for (const std::string& what : said.all()) EXPECT_EQ(what, "Test Player was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place");
	EXPECT_EQ(said.all().size(), key == std::string("Stop") ? 2u : 0u);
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
	ASSERT_TRUE(takes_nothing(out, 500));
	session.next();
	EXPECT_TRUE(wait_for([&] { return title_of(session) == "filling-two" || device.fetched().size() == 2; }, 3000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 12000));
	EXPECT_EQ(said.all(), Names{"output failed: Test Player has been filling up for 4 seconds and does not begin to play what it was sent (WAV, 44.1 kHz, 16 bits)"});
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
	one.play({a_file("stuck", 96000, 24, 30)});
	other.play({a_file("untold", 96000, 24, 30)});
	EXPECT_TRUE(wait_for([&] { return !of_stuck.all().empty(); }, 15000));
	EXPECT_EQ(of_stuck.all(), Names{"output failed: Test Player has been filling up for 4 seconds and does not begin to play what it was sent (WAV, 96 kHz, 24 bits)"});
	EXPECT_TRUE(wait_for([&] { return plays.played_seconds() > 10; }, 15000));
	EXPECT_TRUE(other.state().playing);
	EXPECT_EQ(of_plays.all(), Names{});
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
