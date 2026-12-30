// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Google Cast (cast.h) and what it rests on: JSON (json_lite.h), multicast DNS (mdns.h), the
// encrypted connection (tls_stream.h), and playing to a Cast device as to any player on the
// network, against a stand-in device (fake_cast.h).
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "engine/cast.h"
#include "engine/http_lite.h"
#include "engine/json_lite.h"
#include "engine/mdns.h"
#include "engine/net.h"
#include "engine/session.h"
#include "engine/tls_stream.h"
#include "engine/upnp_output.h"
#include "fake_cast.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

using Names = std::vector<std::string>;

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

bool write_all(UpnpOutput& out, const Bytes& audio, size_t piece = 6000) {
	const std::atomic<bool> abort{false};
	for (size_t at = 0; at < audio.size(); at += piece)
		if (!out.write(audio.data() + at, std::min(piece, audio.size() - at), abort)) return false;
	return true;
}

Bytes audio_of(const fake::Renderer::Fetch& fetch) { return fake::Renderer::music_of(fetch); }

UpnpOutput::Options to(const fake::Cast& device) {
	UpnpOutput::Options o = cast_output_options(device.device());
	o.port = 0;
	o.only_here = true;
	o.own_address = "127.0.0.1";
	return o;
}

bool has(const Names& all, const std::string& one) { return std::find(all.begin(), all.end(), one) != all.end(); }

}  // namespace

TEST(Json, ReadAndWritten) {
	Json v;
	std::string why;
	ASSERT_TRUE(parse_json(R"( {"type":"MEDIA_STATUS","requestId":7,"status":[{"currentTime":12.5,"playerState":"PLAYING","media":{"contentId":"http://a/b"}}],
	                          "ok":true,"none":null,"text":"tab\there \"q\" \u00e9 \ud83c\udfb5 \/"} )", v, &why)) << why;
	EXPECT_EQ(v["type"].str(), "MEDIA_STATUS");
	EXPECT_EQ(v["requestId"].num(), 7);
	ASSERT_EQ(v["status"].items.size(), 1u);
	EXPECT_EQ(v["status"].items[0]["currentTime"].num(), 12.5);
	EXPECT_EQ(v["status"].items[0]["media"]["contentId"].str(), "http://a/b");
	EXPECT_TRUE(v["ok"].boolean);
	EXPECT_TRUE(v["none"].is_null());
	EXPECT_TRUE(v["not there"].is_null());
	EXPECT_TRUE(v["type"]["deeper"].is_null());                     // asking a text for a field gives nothing, not a fault
	EXPECT_EQ(v["text"].str(), "tab\there \"q\" \xC3\xA9 \xF0\x9F\x8E\xB5 /");
	// Written and read again: the same.
	Json again;
	ASSERT_TRUE(parse_json(v.dump(), again, &why)) << why;
	EXPECT_EQ(again.dump(), v.dump());
	EXPECT_EQ(Json::object().set("a", Json::of(3)).set("b", Json::text("x\"y")).set("a", Json::of(-1.25)).dump(), R"({"a":-1.25,"b":"x\"y"})");
	// Numbers come back as they were: small ones, large ones, minus nought (the fuzzer's first find).
	for (const char* number : {"-11E-11", "-111E-111", "-0.0000000004", "1e-300", "123456789.123456789", "1e20", "-0", "0.1"}) {
		Json n, back;
		ASSERT_TRUE(parse_json(number, n)) << number;
		ASSERT_TRUE(parse_json(n.dump(), back)) << n.dump();
		EXPECT_EQ(back.dump(), n.dump()) << number;
		EXPECT_EQ(back.num(), n.num()) << number;
	}
	// What is not JSON is no value at all.
	for (const char* bad : {"", "{", "{\"a\":}", "[1,]", "{\"a\" 1}", "01x", "\"open", "tru", "[1] 2", "{\"a\":1,}", "\"\\x\"", "\"\x01\"", "-", "1.", "1e"})
		EXPECT_FALSE(parse_json(bad, v)) << bad;
	std::string deep(64, '[');
	deep += std::string(64, ']');
	EXPECT_TRUE(parse_json(deep, v));
	deep = std::string(65, '[') + std::string(65, ']');
	EXPECT_FALSE(parse_json(deep, v, &why));
	EXPECT_NE(why.find("deep"), std::string::npos) << why;
}

// What a device says it closed is kept short however many CLOSEs it sends (each of its names
// was kept, as often as it was sent: a device could fill this computer's memory). S10 of the
// audit of 2026-12-11.
TEST(Cast, WhatADeviceClosedIsKeptShort) {
	std::vector<std::string> closed;
	for (int i = 0; i < 100000; ++i) note_closed(closed, "sender-" + std::to_string(i));
	EXPECT_LE(closed.size(), 64u);
	EXPECT_NE(std::find(closed.begin(), closed.end(), "sender-99999"), closed.end());
	for (int i = 0; i < 1000; ++i) note_closed(closed, "web-7");
	EXPECT_EQ(std::count(closed.begin(), closed.end(), "web-7"), 1);
	EXPECT_NE(std::find(closed.begin(), closed.end(), "sender-99999"), closed.end());
}

TEST(Cast, TheMessagesAsTheyGoOverTheWire) {
	CastMessage m;
	m.source = "sender-arietta";
	m.destination = "receiver-0";
	m.space = "urn:x-cast:com.google.cast.tp.connection";
	m.text = R"({"type":"CONNECT"})";
	const std::string frame = cast_frame(m);
	// Four bytes of length, then the protocol buffer: version 0, the three names, a text payload.
	ASSERT_GE(frame.size(), 4u);
	const size_t n = (size_t)(unsigned char)frame[0] << 24 | (size_t)(unsigned char)frame[1] << 16 | (size_t)(unsigned char)frame[2] << 8 | (unsigned char)frame[3];
	EXPECT_EQ(n, frame.size() - 4);
	EXPECT_EQ(frame.substr(4, 4), std::string("\x08\x00\x12\x0e", 4));
	EXPECT_EQ(frame.substr(8, 14), "sender-arietta");
	CastMessage back;
	ASSERT_TRUE(read_cast_message(std::string_view(frame).substr(4), back));
	EXPECT_EQ(back.source, m.source);
	EXPECT_EQ(back.destination, m.destination);
	EXPECT_EQ(back.space, m.space);
	EXPECT_EQ(back.text, m.text);
	EXPECT_FALSE(back.binary);
	// Fields it does not know are passed over (a later version's), of every kind of wire.
	std::string more = frame.substr(4);
	more += std::string("\x48\x96\x01", 3);                         // field 9, a varint
	more += std::string("\x51", 1) + std::string(8, '\0');           // field 10, eight bytes
	more += std::string("\x5d", 1) + std::string(4, '\0');           // field 11, four bytes
	more += std::string("\x62\x02hi", 4);                            // field 12, a length
	ASSERT_TRUE(read_cast_message(more, back));
	EXPECT_EQ(back.text, m.text);
	// Cut anywhere, or with a length beyond what is there, it is no message.
	for (size_t cut = 0; cut + 1 < frame.size() - 4; ++cut) {
		const std::string part = frame.substr(4, cut);
		CastMessage x;
		if (read_cast_message(part, x)) EXPECT_TRUE(!x.source.empty() || !x.destination.empty());
	}
	EXPECT_FALSE(read_cast_message(std::string("\x12\x7f" "abc", 5), back));
	EXPECT_FALSE(read_cast_message(std::string("\x12\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff", 11), back));
	EXPECT_FALSE(read_cast_message(std::string("\x0f\x00", 2), back));        // wire type 7: none
	EXPECT_FALSE(read_cast_message("", back));
	// Where devices are kept.
	CastDevice d;
	ASSERT_TRUE(parse_cast_where(" 192.168.1.30 ", d));
	EXPECT_EQ(d.where(), "192.168.1.30:8009");
	ASSERT_TRUE(parse_cast_where("cast://kitchen.local:32187", d));
	EXPECT_EQ(d.where(), "kitchen.local:32187");
	for (const char* bad : {"", "http://192.168.1.30/", "a b", "1.2.3.4:0", "1.2.3.4:70000", "1.2.3.4:x", "user@host", "host:"})
		EXPECT_FALSE(parse_cast_where(bad, d)) << bad;
}

namespace {

// A name as it goes over the wire.
std::string wire_name(const std::vector<std::string>& parts) {
	std::string out;
	for (const std::string& p : parts) {
		out += (char)p.size();
		out += p;
	}
	return out + std::string(1, '\0');
}

std::string u16(unsigned v) { return std::string{(char)(v >> 8), (char)(v & 0xFF)}; }

std::string record(const std::string& name, unsigned type, const std::string& data) { return name + u16(type) + u16(0x8001) + std::string("\0\0\x11\x94", 4) + u16((unsigned)data.size()) + data; }

}  // namespace

TEST(Mdns, WhatDevicesSayOfThemselves) {
	const std::string q = mdns_question({"_googlecast._tcp", "_raop._tcp"}, 0x1234);
	EXPECT_EQ(q.substr(0, 12), std::string("\x12\x34\x00\x00\x00\x02\x00\x00\x00\x00\x00\x00", 12));
	EXPECT_EQ(q.substr(12), wire_name({"_googlecast", "_tcp", "local"}) + u16(12) + u16(1) + wire_name({"_raop", "_tcp", "local"}) + u16(12) + u16(1));

	// An answer as a Chromecast gives it: a pointer to its instance (whose name points back into
	// the packet), its port and target, its text.
	const std::string kind = wire_name({"_googlecast", "_tcp", "local"});
	std::string p = std::string("\0\0\x84\0\0\0\0\x03\0\0\0\0", 12);
	const size_t kind_at = p.size();
	const std::string instance = std::string("\x0f") + "Chromecast-abcd" + "\xc0" + (char)kind_at;
	std::string txt;
	for (const std::string& t : {std::string("id=abcd1234"), std::string("md=Chromecast Audio"), std::string("fn=Living room"), std::string("noequals")}) txt += (char)t.size() + t;
	p += record(kind, 12, instance);
	const size_t instance_at = kind_at + kind.size() + 10;
	const std::string to_instance = std::string("\xc0") + (char)instance_at;
	p += record(to_instance, 33, u16(0) + u16(0) + u16(8009) + wire_name({"abcd", "local"}));
	p += record(to_instance, 16, txt);
	MdnsAnswers answers;
	answers.read(p, "192.168.1.30");
	std::vector<MdnsService> found = answers.services({"_googlecast._tcp"});
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].instance, "Chromecast-abcd");
	EXPECT_EQ(found[0].address, "192.168.1.30");
	EXPECT_EQ(found[0].port, 8009);
	EXPECT_EQ(found[0].value("FN"), "Living room");
	EXPECT_EQ(found[0].value("md"), "Chromecast Audio");
	EXPECT_EQ(found[0].value("noequals"), "");
	EXPECT_TRUE(answers.services({"_raop._tcp"}).empty());

	// Another computer that claims the same instance with another port is not believed: what a
	// device says of itself, it says from where it is.
	std::string other = std::string("\0\0\x84\0\0\0\0\x01\0\0\0\0", 12) + record(wire_name({"Chromecast-abcd", "_googlecast", "_tcp", "local"}), 33, u16(0) + u16(0) + u16(1234) + wire_name({"evil", "local"}));
	answers.read(other, "192.168.1.99");
	found = answers.services({"_googlecast._tcp"});
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].port, 8009);
	// A house full of printers and telephones does not use up the room there is for what was asked for.
	MdnsAnswers busy({"_googlecast._tcp"});
	for (int i = 0; i < 100; ++i)
		busy.read(std::string("\0\0\x84\0\0\0\0\x01\0\0\0\0", 12) + record(wire_name({"Printer " + std::to_string(i), "_ipp", "_tcp", "local"}), 33, u16(0) + u16(0) + u16(631) + wire_name({"p", "local"})), "192.168.1.40");
	busy.read(p, "192.168.1.30");
	EXPECT_EQ(busy.services({"_googlecast._tcp"}).size(), 1u);
	// A question is no answer; a pointer forward, round, or out of the packet is nothing.
	MdnsAnswers none;
	none.read(q, "192.168.1.31");
	std::string loop = std::string("\0\0\x84\0\0\0\0\x01\0\0\0\0", 12) + "\xc0\x0c" + u16(12) + u16(1) + std::string("\0\0\0\0", 4) + u16(2) + "\xc0\x0c";
	none.read(loop, "192.168.1.32");
	std::string forward = std::string("\0\0\x84\0\0\0\0\x01\0\0\0\0", 12) + "\xc0\x40" + u16(33) + u16(1) + std::string("\0\0\0\0", 4) + u16(6) + std::string(6, '\0');
	none.read(forward, "192.168.1.33");
	EXPECT_TRUE(none.services({"_googlecast._tcp"}).empty());
	// Cut anywhere: nothing that is not there is read.
	for (size_t cut = 0; cut < p.size(); ++cut) {
		MdnsAnswers part;
		part.read(std::string_view(p).substr(0, cut), "192.168.1.34");
		for (const MdnsService& s : part.services({"_googlecast._tcp"})) EXPECT_EQ(s.port, 8009);
	}
}

#if ARIETTA_HAVE_OPENSSL

TEST(Tls, AConnectionIsEncryptedAndItsEndsAreSaid) {
	std::string certificate, key;
	ASSERT_TRUE(TlsStream::make_certificate(certificate, key));
	net::Listener listener;
	ASSERT_TRUE(listener.listen(0, nullptr, true));
	std::thread server([&] {
		net::Stream c = listener.accept(3000);
		std::unique_ptr<TlsStream> t = TlsStream::accept(std::move(c), certificate, key, 3000);
		if (!t) return;
		char buffer[64];
		const long n = t->read(buffer, sizeof buffer, 3000);
		if (n > 0) t->write_all(buffer, (size_t)n, 3000);
	});
	std::string why;
	std::unique_ptr<TlsStream> c = TlsStream::connect("127.0.0.1", listener.port(), 3000, &why);
	ASSERT_TRUE(c) << why;
	EXPECT_EQ(c->own_address(), "127.0.0.1");
	ASSERT_TRUE(c->write_all("hello", 5, 2000));
	char back[16] = {};
	EXPECT_EQ(c->read(back, sizeof back, 3000), 5);
	EXPECT_EQ(std::string(back, 5), "hello");
	server.join();
	EXPECT_EQ(c->read(back, sizeof back, 3000), 0);                  // the other side has gone
	// Something that is no encrypted connection: said, and in time.
	net::Listener plain;
	ASSERT_TRUE(plain.listen(0, nullptr, true));
	std::thread talker([&] {
		net::Stream s = plain.accept(3000);
		s.write_all("HTTP/1.1 400 No\r\n\r\n", 19, 1000);
	});
	const auto from = std::chrono::steady_clock::now();
	EXPECT_FALSE(TlsStream::connect("127.0.0.1", plain.port(), 3000, &why));
	EXPECT_FALSE(why.empty());
	EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(2900));
	talker.join();
}

TEST(CastOutput, TheDeviceFetchesWhatIsPlayedSampleForSample) {
	fake::Cast device;
	UpnpOutput out(to(device));
	const DeviceCaps caps = out.capabilities();
	EXPECT_EQ(caps.name, "Test Cast");
	EXPECT_EQ(caps.rates, (std::vector<uint32_t>{44100, 48000, 88200, 96000}));     // what Google says its devices play
	EXPECT_EQ(caps.max_bits, 24u);
	EXPECT_TRUE(caps.dsd_rates.empty());
	std::string why;
	ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
	EXPECT_EQ(out.path().text, "as it is to Test Cast over the network by Google Cast (WAV, 44.1 kHz, 16 bits); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
	// Its media player started, connected to, and told what to play: no more than that.
	const Names orders = device.orders();
	ASSERT_GE(orders.size(), 5u);
	EXPECT_EQ(orders[0], "CONNECT receiver-0");
	EXPECT_TRUE(has(orders, "LAUNCH"));
	EXPECT_TRUE(has(orders, "CONNECT web-5"));
	EXPECT_EQ(orders.back(), "LOAD audio/wav");
	const Bytes first = noise(44100 * 4 * 6 / 10, 1), second = noise(44100 * 4 * 5 / 10, 2);
	ASSERT_TRUE(write_all(out, first));
	ASSERT_TRUE(write_all(out, second));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	const std::vector<fake::Renderer::Fetch> fetched = device.player().fetched();
	ASSERT_EQ(fetched.size(), 1u);
	Bytes all = first;
	all.insert(all.end(), second.begin(), second.end());
	EXPECT_EQ(audio_of(fetched[0]), all);
	out.close();
	ASSERT_TRUE(wait_for([&] { return device.pongs() > 0; }, 3000));                // its pings are answered
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];                      // and its volume never touched
	EXPECT_EQ(device.connections(), 1);
	EXPECT_TRUE(device.player().faults().empty()) << device.player().faults()[0];
}

// Each track by itself, with what the television is to show of it; the next one is loaded when the one before is over.
TEST(CastOutput, EachTrackIsShownByItsNameAndPicture) {
	fake::Cast device;
	UpnpOutput::Options options = to(device);
	options.picture = [](const Output::Coming& c) { return c.album; };
	options.picture_bytes = [](const std::string&) { return Bytes{0xFF, 0xD8, 9}; };
	std::vector<QueueItem> songs;
	Bytes all;
	for (int n = 0; n < 2; ++n) {
		Bytes audio = noise(44100 * 4 * 3, 30 + (unsigned)n);
		std::fill(audio.end() - 4410 * 4, audio.end(), (uint8_t)0);
		QueueItem q;
		q.title = n ? "Two" : "One \"1\"";
		q.artist = "Somebody";
		q.album = "Both";
		q.ref = {test_files::write_file("cast-shown-" + std::to_string(n) + ".wav", test_files::wav(2, 44100, 16, audio))};
		songs.push_back(q);
		all.insert(all.end(), audio.begin(), audio.end());
	}
	std::mutex mutex;
	Names said;
	SessionEvents events;
	events.on_error = events.on_notice = [&](const std::string& what) {
		std::lock_guard lock(mutex);
		said.push_back(what);
	};
	Session session(std::make_unique<UpnpOutput>(options), events);
	session.play(songs);
	ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
	const std::vector<Json> shown = device.shown();
	ASSERT_EQ(shown.size(), 2u);
	EXPECT_EQ(shown[0]["title"].str(), "One \"1\"");
	EXPECT_EQ(shown[1]["title"].str(), "Two");
	for (const Json& one : shown) {
		EXPECT_EQ(one["artist"].str(), "Somebody");
		EXPECT_EQ(one["albumName"].str(), "Both");
		HttpAnswer picture;
		ASSERT_TRUE(http_ask("GET", one["images"].items.at(0)["url"].str(), {}, {}, picture));
		EXPECT_EQ(picture.body, "\xFF\xD8\x09");
	}
	Bytes heard;
	for (const fake::Renderer::Fetch& f : device.player().fetched()) heard.insert(heard.end(), f.body.begin() + 44, f.body.end());
	EXPECT_TRUE(heard == all) << heard.size() << " of " << all.size();
	std::lock_guard lock(mutex);
	EXPECT_EQ(said, Names{});
}

TEST(CastOutput, JumpsAndPausesAndTheVolumeInTheSamples) {
	fake::Cast device;
	UpnpOutput out(to(device));
	std::string why;
	ASSERT_TRUE(out.open(pcm(48000, PcmFormat::S32, 24), &why)) << why;
	const Bytes before = noise(48000 * 8, 11), after = noise(48000 * 8 * 6 / 10, 12);
	ASSERT_TRUE(write_all(out, before, 8000));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 48000 * 8 / 5; }));
	out.discard();
	EXPECT_EQ(device.orders().back(), "STOP");
	ASSERT_TRUE(write_all(out, after, 8000));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > before.size() + 48000 * 8 / 10; }));
	out.set_paused(true);
	EXPECT_EQ(device.orders().back(), "PAUSE");
	ASSERT_TRUE(wait_for([&] { return device.player().state() == "PAUSED_PLAYBACK"; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	const uint64_t held = out.played_bytes();
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	EXPECT_LE(out.played_bytes() - held, (uint64_t)(48000 * 8 * 0.6));
	out.set_paused(false);
	EXPECT_EQ(device.orders().back(), "PLAY");
	// Arietta's own volume is in the samples; the device's is left as it is.
	EXPECT_TRUE(out.set_gain(0.5));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	const std::vector<fake::Renderer::Fetch> fetched = device.player().fetched();
	ASSERT_EQ(fetched.size(), 2u);
	EXPECT_NE(fetched[0].address, fetched[1].address);
	EXPECT_EQ(audio_of(fetched[1]).size(), after.size() / 4 * 3);    // 24 bits a sample on the wire
	EXPECT_TRUE(device.faults().empty()) << device.faults()[0];
	EXPECT_TRUE(device.player().faults().empty()) << device.player().faults()[0];
}

// A device that falls silent on more than 48 kHz and 16 bits is sent that, and never bare
// samples: Cast devices take none. One that refuses WAV altogether says so.
TEST(CastOutput, WhatADeviceDoesNotTakeIsSentPlainerAsFarAsItCanBe) {
	{
		fake::Cast device({.player = {.only_plain = true}});
		QueueItem item;
		item.ref = {test_files::write_file("cast-high.wav", test_files::wav(2, 96000, 24, noise(96000 * 6 * 5, 51)))};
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
		ASSERT_TRUE(wait_for([&] { return device.player().fetched().size() == 2; }, 15000));
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 20000));
		{
			std::lock_guard lock(mutex);
			EXPECT_TRUE(errors.empty()) << errors[0];
			ASSERT_FALSE(notices.empty());
			EXPECT_EQ(notices[0], "Test Cast stopped playing what it was sent (WAV, 96 kHz, 24 bits); carrying on another way");
		}
		const std::vector<fake::Renderer::Fetch> fetched = device.player().fetched();
		ASSERT_GE(fetched[1].body.size(), 44u);
		const uint8_t* h = fetched[1].body.data();
		EXPECT_EQ(h[24] | h[25] << 8 | h[26] << 16, 48000);
		EXPECT_EQ(h[34], 16);
		EXPECT_EQ(fetched[1].kind, "audio/wav");
	}
	{
		fake::Cast device({.refuses = "audio/wav"});
		UpnpOutput out(to(device));
		std::string why;
		EXPECT_FALSE(out.open(pcm(96000, PcmFormat::S32, 24), &why));
		EXPECT_EQ(why, "Test Cast did not take what it was sent (WAV, 96 kHz, 24 bits): it did not load it (LOAD_FAILED); at the next try it is sent nothing above 48 kHz and 16 bits");
		EXPECT_FALSE(out.open(pcm(48000, PcmFormat::S16, 16), &why));
		EXPECT_EQ(why.find("bare"), std::string::npos) << why;
		const Names orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "LOAD audio/wav"), 3);       // the second time without a length too, and never as bare samples
	}
}

// Another phone casts something else in the middle of the music: the device is left to it, and it is
// said. (Until 2026-12-24 Arietta started its own media player over the other's five seconds later,
// and sent it 48 kHz and 16 bits from then on.)
TEST(CastOutput, ADeviceTakenByAnotherAppIsLeftToIt) {
	fake::Cast device({.closes_after_load = true, .closes_after_ms = 6500});
	QueueItem item;
	item.ref = {test_files::write_file("cast-taken.wav", test_files::wav(2, 96000, 24, Bytes(96000 * 6 * 30, 0)))};
	item.title = "Taken";
	std::mutex mutex;
	std::vector<std::string> said;
	SessionEvents on;
	on.on_error = on.on_notice = [&](const std::string& s) {
		std::lock_guard lock(mutex);
		said.push_back(s);
	};
	Session session(std::make_unique<UpnpOutput>(to(device)), on);
	session.play({item});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 5; }, 20000));
	ASSERT_TRUE(wait_for([&] {
		std::lock_guard lock(mutex);
		return !said.empty();
	}, 12000));
	EXPECT_TRUE(wait_for([&] { return session.state().paused; }, 2000));
	const Names orders = device.orders();
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "LAUNCH"), 1);
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "LOAD audio/wav"), 1);
	std::lock_guard lock(mutex);
	EXPECT_EQ(said, Names{"Test Cast was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place"});
}

// The connection to a device lost for a moment while it plays (the network), and made again: it is
// followed, paused and stopped as before. (Arietta did not go back to the media player that ran: its
// time stood still until the next new stream, "pause" was not sent, a stop there not seen.) Where
// another sender has started the same media player for itself meanwhile, that is not Arietta's.
TEST(CastOutput, AConnectionLostAndMadeAgainIsAsBefore) {
	// (Of little music in hand, what came of it cannot be told by whether it had any left; that it is another's now, the device says.)
	for (const double holds : {1.5, 0.3}) {
		SCOPED_TRACE(holds);
		fake::Cast device({.player = {.holds = holds}});
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		ASSERT_TRUE(write_all(out, Bytes(44100 * 4 * 12, 0)));
		const auto here = [&] { return (double)out.played_bytes() / (44100 * 4); };
		ASSERT_TRUE(wait_for([&] { return here() > 1; }));
		device.drop();
		ASSERT_TRUE(wait_for([&] { return device.connections() == 2; }));
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		EXPECT_NEAR(here(), device.player().played_seconds(), 0.6);
		out.set_paused(true);
		EXPECT_TRUE(wait_for([&] { return device.player().state() == "PAUSED_PLAYBACK"; }, 1000));
		EXPECT_TRUE(has(device.orders(), "PAUSE"));
		out.set_paused(false);
		EXPECT_TRUE(wait_for([&] { return device.player().state() == "PLAYING"; }, 1000));
		EXPECT_FALSE(out.failed()) << out.last_error();

		device.drop(true);
		ASSERT_TRUE(wait_for([&] { return device.connections() == 3; }));
		EXPECT_TRUE(wait_for([&] { return out.paused_there(nullptr) == true; }, 9000));
		const Names orders = device.orders();
		EXPECT_EQ(std::count(orders.begin(), orders.end(), "LAUNCH"), 1);
		out.set_paused(true);                                       // (nothing of the other sender's is paused, or stopped)
		out.close();
		EXPECT_EQ(device.player().state(), "PLAYING");
		EXPECT_EQ(device.faults(), Names{});
	}
}

// A device whose media player is taken over by another phone, or whose connection is lost, or
// that is not there at all.
TEST(CastOutput, WhatComesBetweenItAndArietta) {
	{
		// The connection lost in the middle of a stream: connected again, the stream plays on.
		fake::Cast device;
		UpnpOutput out(to(device));
		std::string why;
		ASSERT_TRUE(out.open(pcm(44100, PcmFormat::S16, 16), &why)) << why;
		const Bytes audio = noise(44100 * 4 * 2, 61);
		ASSERT_TRUE(write_all(out, audio));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 2; }));
		device.drop();
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 10000));
		EXPECT_FALSE(out.failed()) << out.last_error();
		EXPECT_EQ(audio_of(device.player().fetched()[0]), audio);
		EXPECT_GE(device.connections(), 2);
	}
	{
		// Nobody at that port: said in words.
		net::Listener nobody;
		ASSERT_TRUE(nobody.listen(0, nullptr, true));
		CastDevice gone;
		gone.address = "127.0.0.1";
		gone.port = nobody.port();
		gone.name = "Kitchen";
		nobody.close();
		UpnpOutput::Options o = cast_output_options(gone);
		o.port = 0;
		o.only_here = true;
		UpnpOutput out(o);
		std::string why;
		EXPECT_FALSE(out.open(pcm(44100, PcmFormat::S16, 16), &why));
		EXPECT_EQ(why.rfind("Kitchen cannot be reached (", 0), 0u) << why;
		CastDevice found;
		EXPECT_FALSE(cast_at("127.0.0.1:" + std::to_string(gone.port), found, &why));
		EXPECT_FALSE(why.empty());
	}
	{
		// A device found by its address alone, where multicast DNS gets no answer: it takes a Cast connection.
		fake::Cast device;
		CastDevice found;
		std::string why;
		ASSERT_TRUE(cast_at("127.0.0.1:" + std::to_string(device.device().port), found, &why)) << why;
		EXPECT_EQ(found.name, "Cast device at 127.0.0.1");
		EXPECT_EQ(found.port, device.device().port);
		EXPECT_FALSE(has(device.orders(), "LAUNCH"));                // asked what it runs, and nothing started
	}
}

#endif
