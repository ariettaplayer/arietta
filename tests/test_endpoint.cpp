// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Arietta's own endpoint (endpoint_protocol.h): the endpoint plays into a test output on this
// computer, and Arietta plays to it through EndpointOutput, as to any output.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <mutex>
#include <random>
#include <thread>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "engine/ctdb.h"
#include "engine/endpoint_output.h"
#include "engine/endpoint_server.h"
#include "engine/player.h"
#include "engine/session.h"
#include "engine/sha256.h"
#include "fake_output.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

std::string digest_text(const Digest& d) { return hex(d.data(), d.size()); }

bool wait_for(const std::function<bool()>& what, int ms = 10000) {
	if (std::getenv("ARIETTA_TEST_EMULATED")) ms *= 10;
	for (int i = 0; i < ms / 2; ++i) {
		if (what()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return what();
}

// An endpoint on this computer, playing into a test output.
struct Endpoint {
	std::shared_ptr<fake::State> heard = std::make_shared<fake::State>();
	std::string keys;
	std::mutex mutex;
	std::vector<std::string> said;
	std::unique_ptr<endpoint::Server> server;

	int pause_after_welcome_ms = 0;

	explicit Endpoint(const std::string& name, uint16_t port = 0, const std::string& file = {}, int pause = 0) : pause_after_welcome_ms(pause) {
		keys = (test_files::temp_dir() / ((file.empty() ? name : file) + "-endpoint-keys")).generic_string();
		std::filesystem::remove(keys);
		heard->exact = true;
		heard->caps.name = "Test DAC";
		heard->caps.rates = {44100, 48000, 96000};
		heard->caps.max_bits = 24;
		heard->caps.channels = 2;
		heard->caps.dsd_rates = {2822400};
		start(name, port);
	}
	void start(const std::string& name, uint16_t port) {
		endpoint::Server::Options o;
		o.name = name;
		o.port = port;
		o.only_here = true;
		o.keys_file = keys;
		o.make_output = [this](std::string*) -> std::unique_ptr<Output> {
			{
				// A new output begins at full volume, as every real one does (the test outputs share
				// one state, in which the last one's volume would stand).
				std::lock_guard lock(heard->mutex);
				heard->gain = 1.0;
			}
			return std::make_unique<fake::Output>(heard);
		};
		o.say = [this](const std::string& words) {
			std::lock_guard lock(mutex);
			said.push_back(words);
		};
		o.quiet_ms = 3000;
		o.pause_after_welcome_ms = pause_after_welcome_ms;
		server = std::make_unique<endpoint::Server>(std::move(o));
		std::string error;
		EXPECT_TRUE(server->start(&error)) << error;
	}
	EndpointOutput::Options sender(const std::string& keys_name, bool with_figures = true) const {
		EndpointOutput::Options o;
		o.host = "127.0.0.1";
		o.port = server->port();
		o.keys_file = (test_files::temp_dir() / keys_name).generic_string();
		o.name = "Test Arietta";
		if (with_figures) o.figures = server->figures();
		return o;
	}
	bool told(const std::string& part) {
		std::lock_guard lock(mutex);
		for (const std::string& s : said)
			if (s.find(part) != std::string::npos) return true;
		return false;
	}
};

// The network between an endpoint and Arietta: it passes on what comes, until its connections are
// cut (as when the endpoint's computer starts again). Of those that come then, the first
// `unanswered` are taken and get no answer (it is not quite back yet).
class Between {
public:
	explicit Between(uint16_t port) : to_(port) {
		std::string why;
		EXPECT_TRUE(listener_.listen(0, &why, true)) << why;
		accepting_ = std::thread([this] {
			while (!stop_) {
				net::Stream s = listener_.accept(50);
				if (!s.valid()) continue;
				++came_;
				const bool mute = unanswered_ > 0;
				if (mute) --unanswered_;
				passing_.emplace_back([this, mute, cuts = cuts_.load(), which = came_.load() - 1, s = std::move(s)]() mutable { pass(s, mute, cuts, which); });
			}
		});
	}
	~Between() {
		stop_ = true;
		accepting_.join();
		for (std::thread& t : passing_) t.join();
	}
	uint16_t port() const { return listener_.port(); }
	int came() const { return came_; }
	void cut(int unanswered) {
		unanswered_ = unanswered;
		++cuts_;
	}
	// What Arietta sends on this connection (0: the first that came) does not get through until it is
	// another one's turn (-1: none's). What the endpoint says does.
	void hold(int connection) {
		held_ = connection;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));      // (it may just be waiting for something to pass on)
	}

private:
	void pass(net::Stream& a, bool mute, int cuts, int which) {
		std::vector<char> piece(65536);
		if (mute) {
			while (!stop_)
				if (a.readable(20) && a.read(piece.data(), piece.size(), 0) == 0) return;      // given up there
			return;
		}
		net::Stream b = net::connect_to("127.0.0.1", to_, 2000);
		while (!stop_ && cuts_ == cuts && b.valid()) {
			for (const auto& [from, into] : {std::pair{&a, &b}, std::pair{&b, &a}}) {
				if (from == &a && held_ == which) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
					continue;
				}
				if (!from->readable(1)) continue;
				const long n = from->read(piece.data(), piece.size(), 0);
				if (n <= 0 || !into->write_all(piece.data(), (size_t)n, 5000)) return;
			}
		}
	}

	net::Listener listener_;
	const uint16_t to_;
	std::atomic<bool> stop_{false};
	std::atomic<int> cuts_{0}, unanswered_{0}, came_{0}, held_{-1};
	std::list<std::thread> passing_;
	std::thread accepting_;
};

Bytes noise(size_t bytes, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes b(bytes);
	for (auto& v : b) v = (uint8_t)rng();
	return b;
}

AudioFormat pcm16(uint32_t rate = 44100, uint32_t channels = 2) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	return f;
}

}  // namespace

// The standard's own examples (FIPS 180-4's, and RFC 4231's for HMAC).
TEST(Sha256, TheStandardsOwnExamples) {
	EXPECT_EQ(digest_text(sha256("abc", 3)), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	EXPECT_EQ(digest_text(sha256("", 0)), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	const std::string two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	EXPECT_EQ(digest_text(sha256(two_blocks.data(), two_blocks.size())), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	Sha256 million;
	const std::string as(1000, 'a');
	for (int i = 0; i < 1000; ++i) million.add(as);
	EXPECT_EQ(digest_text(million.done()), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
	const std::string key1(20, '\x0b'), data1 = "Hi There";
	EXPECT_EQ(digest_text(hmac_sha256(key1.data(), key1.size(), data1.data(), data1.size())), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
	const std::string key2 = "Jefe", data2 = "what do ya want for nothing?";
	EXPECT_EQ(digest_text(hmac_sha256(key2.data(), key2.size(), data2.data(), data2.size())), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
	const std::string key6(131, '\xaa'), data6 = "Test Using Larger Than Block-Size Key - Hash Key First";
	EXPECT_EQ(digest_text(hmac_sha256(key6.data(), key6.size(), data6.data(), data6.size())), "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
	Digest a = sha256("x", 1), b = a;
	EXPECT_TRUE(same_digest(a, b));
	b[31] ^= 1;
	EXPECT_FALSE(same_digest(a, b));
}

// What one side writes, the other reads back; what is no message of the kind is refused.
TEST(Endpoint, WhatIsSentIsReadBack) {
	AudioFormat f = pcm16(96000, 6);
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	f.layout = default_layout(6);
	DeviceCaps c;
	c.id = "alsa_output.usb-dac";
	c.name = "USB DAC";
	c.hardware = true;
	c.rates = {44100, 48000, 192000};
	c.max_bits = 32;
	c.formats = {"S32LE", "S24LE"};
	c.channels = 8;
	c.layouts = {{2, default_layout(2)}, {6, default_layout(6)}};
	c.dsd_rates = {2822400, 5644800};
	c.streams = {{Coding::Ac3, 6, {48000}}};
	c.part = "outputs 1 and 2 of 4";
	OutputPath p;
	p.text = "bit-perfect to USB DAC (96 kHz, S32LE)";
	p.device = "USB DAC";
	p.system_rate = 96000;
	p.device_bits = 32;
	p.exact = p.unchanged = p.verified = true;
	p.own_gain = 0.5;
	p.changes = 2;
	p.way.head = fact(Phrase::PcmTo, {96000}, {"USB DAC"});
	p.way.changes = {fact(Phrase::SystemResamples, {96000, 48000}), fact(Phrase::SharedWith, {}, {"One", "Two"})};
	p.way.unknown = {fact(Phrase::DeviceFormat)};
	p.way.how = fact(Phrase::WindowsShared);
	p.way.then = fact(Phrase::OwnControl, {-12, -12, 0});
	endpoint::Status s;
	s.stream = 3;
	s.generation = 7;
	s.received = 123456789012ull;
	s.played = 98765;
	s.finish = 2;
	s.finished = true;
	s.starved = 0.25;
	s.failed = true;
	s.can_retry = true;
	s.error = "the device went";
	wire::Writer w;
	endpoint::put(w, f);
	endpoint::put(w, c);
	endpoint::put(w, p);
	endpoint::put(w, s);
	wire::Reader r(w.data());
	AudioFormat f2;
	DeviceCaps c2;
	OutputPath p2;
	endpoint::Status s2;
	ASSERT_TRUE(endpoint::take(r, f2));
	ASSERT_TRUE(endpoint::take(r, c2));
	ASSERT_TRUE(endpoint::take(r, p2));
	ASSERT_TRUE(endpoint::take(r, s2));
	EXPECT_EQ(r.left(), 0u);
	EXPECT_TRUE(f2.same_stream_format(f));
	EXPECT_EQ(f2.bits, 24u);
	EXPECT_EQ(p2.own_gain, 0.5);
	EXPECT_EQ(p2.changes, 2u);
	EXPECT_EQ(c2.name, c.name);
	EXPECT_EQ(c2.rates, c.rates);
	EXPECT_EQ(c2.formats, c.formats);
	EXPECT_EQ(c2.layouts.size(), 2u);
	EXPECT_EQ(c2.layouts[1].speakers, default_layout(6));
	EXPECT_EQ(c2.dsd_rates, c.dsd_rates);
	ASSERT_EQ(c2.streams.size(), 1u);
	EXPECT_EQ(c2.streams[0].coding, Coding::Ac3);
	EXPECT_EQ(c2.part, c.part);
	EXPECT_EQ(p2.text, p.text);
	EXPECT_EQ(p2.way, p.way);
	EXPECT_TRUE(p2.exact && p2.unchanged && p2.verified && !p2.resampled && !p2.shaped);
	EXPECT_EQ(s2.received, s.received);
	EXPECT_EQ(s2.error, s.error);
	EXPECT_TRUE(s2.finished && s2.failed && s2.can_retry);

	// Cut anywhere, or a format Arietta does not play: refused, never read past the end.
	for (size_t cut = 0; cut < w.data().size(); cut += 7) {
		wire::Reader part(w.data().data(), cut);
		AudioFormat a;
		DeviceCaps b;
		OutputPath d;
		endpoint::Status e;
		const bool all = endpoint::take(part, a) && endpoint::take(part, b) && endpoint::take(part, d) && endpoint::take(part, e);
		EXPECT_FALSE(all) << cut;
	}
	for (const uint32_t channels : {0u, 9u}) {
		AudioFormat g = pcm16();
		g.channels = channels;
		wire::Writer gw;
		endpoint::put(gw, g);
		wire::Reader gr(gw.data());
		AudioFormat back;
		EXPECT_FALSE(endpoint::take(gr, back)) << channels;
	}
	// An endpoint of an earlier release says its path in words only; one of a later release may say things this one has
	// no words for, which are its own words then; and more parts than there can be are refused.
	{
		wire::Writer plain;
		plain.text("bit-perfect to USB DAC");
		plain.text("USB DAC");
		plain.u8(0);
		plain.u32(96000);
		plain.u32(32);
		plain.u8(7);
		plain.f64(1.0);
		plain.u32(0);
		const size_t before = plain.data().size();
		wire::Reader pr(plain.data());
		OutputPath old;
		ASSERT_TRUE(endpoint::take(pr, old));
		EXPECT_EQ(old.text, "bit-perfect to USB DAC");
		EXPECT_FALSE(old.way.told());

		OutputPath later;
		later.way.head = fact(Phrase::BitPerfect, {96000}, {"USB DAC"});
		later.way.head.phrase = (Phrase)60000;
		later.way.head.words = "something of a later release";
		later.way.head.numbers = {1e300, std::nan("")};
		wire::Writer lw;
		endpoint::put(lw, later);
		wire::Reader lr(lw.data());
		OutputPath here;
		ASSERT_TRUE(endpoint::take(lr, here));
		EXPECT_EQ(here.way.head.phrase, Phrase::Words);
		EXPECT_EQ(here.way.head.words, "something of a later release");
		EXPECT_EQ(here.way.head.numbers, (std::vector<double>{0, 0}));

		plain.u32((uint32_t)Phrase::BitPerfect);
		plain.text("bit-perfect");
		plain.u32(1000000000u);
		ASSERT_GT(plain.data().size(), before);
		wire::Reader mr(plain.data());
		OutputPath many;
		EXPECT_FALSE(endpoint::take(mr, many));
	}
	EXPECT_TRUE(endpoint::local_address("192.168.1.20"));
	EXPECT_TRUE(endpoint::local_address("10.0.0.1"));
	EXPECT_TRUE(endpoint::local_address("172.31.255.1"));
	EXPECT_TRUE(endpoint::local_address("127.0.0.1"));
	EXPECT_FALSE(endpoint::local_address("172.32.0.1"));
	EXPECT_FALSE(endpoint::local_address("8.8.8.8"));
	EXPECT_FALSE(endpoint::local_address("192.168.1.20x"));
	EXPECT_FALSE(endpoint::local_address(""));
}

// Nobody plays to an endpoint without its key: the figures it shows give one, kept on both sides;
// wrong figures are refused and shut pairing after five; a key of another refuses.
TEST(Endpoint, OnlyWhoHasItsKeyPlaysToIt) {
	Endpoint e("pairing");
	std::filesystem::remove(test_files::temp_dir() / "pairing-sender");
	std::filesystem::remove(test_files::temp_dir() / "pairing-other");
	// No key and no figures: said, nothing played.
	{
		EndpointOutput out(e.sender("pairing-sender", false));
		std::string why;
		EXPECT_FALSE(out.open(pcm16(), &why));
		EXPECT_NE(why.find("has not been paired with this Arietta yet"), std::string::npos) << why;
		EXPECT_NE(why.find("\"pairing\""), std::string::npos) << why;
	}
	// Wrong figures: refused, four times; the fifth shuts pairing for a minute, also for the right ones.
	const std::string right = e.server->figures();
	const std::string wrong = right == "000000" ? "000001" : "000000";
	for (int i = 0; i < 5; ++i) {
		EndpointOutput::Options o = e.sender("pairing-sender");
		o.figures = wrong;
		EndpointOutput out(o);
		std::string why;
		EXPECT_FALSE(out.reach(&why));
		EXPECT_NE(why.find("not the figures this endpoint shows"), std::string::npos) << why;
	}
	{
		EndpointOutput out(e.sender("pairing-sender"));
		std::string why;
		EXPECT_FALSE(out.reach(&why));
		EXPECT_NE(why.find("shut for a minute"), std::string::npos) << why;
	}
	// The endpoint started again (its keys kept): new figures, which pair.
	const uint16_t port = e.server->port();
	e.server.reset();
	e.start("pairing", port);
	EXPECT_NE(e.server->figures(), "");
	{
		EndpointOutput out(e.sender("pairing-sender"));
		std::string why;
		ASSERT_TRUE(out.reach(&why)) << why;
		EXPECT_EQ(out.endpoint_name(), "pairing");
		EXPECT_TRUE(e.told("\"Test Arietta\" at 127.0.0.1 was paired"));
	}
	// The key is kept on both sides: without figures from now on, also after the endpoint starts again.
	e.server.reset();
	e.start("pairing", port);
	{
		EndpointOutput out(e.sender("pairing-sender", false));
		std::string why;
		EXPECT_TRUE(out.reach(&why)) << why;
	}
	// A key of its own making (another Arietta under this one's id with a key the endpoint never gave): refused.
	{
		std::ifstream in(test_files::temp_dir() / "pairing-sender");
		std::string self, endpoint_line;
		std::getline(in, self);
		std::getline(in, endpoint_line);
		const size_t key_at = endpoint_line.find(' ', 9) + 1;
		endpoint_line.replace(key_at, 64, std::string(64, 'a'));
		std::ofstream out(test_files::temp_dir() / "pairing-other");
		out << self << '\n' << endpoint_line << '\n';
	}
	{
		EndpointOutput out(e.sender("pairing-other", false));
		std::string why;
		EXPECT_FALSE(out.reach(&why));
		EXPECT_NE(why.find("does not know this Arietta"), std::string::npos) << why;
	}
	// An endpoint that is not the one paired with (another under its id): it cannot prove the key.
	{
		std::ifstream in(e.keys);
		std::string id_line;
		std::getline(in, id_line);
		// On a port of its own: the one beside the first's, taken before, may be in use.
		Endpoint impostor("impostor");
		impostor.server.reset();
		{
			std::ofstream out(impostor.keys);
			out << id_line << '\n';
		}
		impostor.start("impostor", 0);
		EndpointOutput::Options o = e.sender("pairing-sender", false);
		o.port = impostor.server->port();
		EndpointOutput out(o);
		std::string why;
		EXPECT_FALSE(out.reach(&why));
		EXPECT_NE(why.find("does not know this Arietta"), std::string::npos) << why;
	}
}

// Whoever waits for the endpoint may give that up (net::GiveUp: another song was clicked). The key
// it made in that moment is kept all the same: its figures are others from then on.
TEST(Endpoint, APairingIsSeenThroughWhoeverGivesUp) {
	std::filesystem::remove(test_files::temp_dir() / "seen-through-sender");
	std::filesystem::remove(test_files::temp_dir() / "seen-through-endpoint-keys");
	std::atomic<bool> leaving{false};
	endpoint::Server::Options o;
	o.name = "seen through";
	o.only_here = true;
	o.keys_file = (test_files::temp_dir() / "seen-through-endpoint-keys").generic_string();
	o.make_output = [](std::string*) -> std::unique_ptr<Output> { return std::make_unique<fake::Output>(std::make_shared<fake::State>()); };
	// (Said when the key is made and before it is sent.)
	o.say = [&](const std::string& words) {
		if (words.find("was paired") == std::string::npos) return;
		leaving = true;
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	};
	endpoint::Server server(std::move(o));
	std::string why;
	ASSERT_TRUE(server.start(&why)) << why;
	EndpointOutput::Options to;
	to.host = "127.0.0.1";
	to.port = server.port();
	to.keys_file = (test_files::temp_dir() / "seen-through-sender").generic_string();
	to.name = "Test Arietta";
	to.figures = server.figures();
	{
		EndpointOutput out(to);
		const net::GiveUp unless_wanted(leaving);
		out.reach(&why);
	}
	ASSERT_TRUE(leaving);
	to.figures.clear();
	EndpointOutput out(to);
	EXPECT_TRUE(out.reach(&why)) << why;
}

// An endpoint is left running for months, and anybody on its network may connect to it. Each
// connection has a thread for its handshake; one that is over is let go of. They were kept until
// the endpoint stopped, the remains of a thread for each connection ever made: some tens of
// thousands of connections that say nothing (a minute's work from anywhere on the network) left
// the system unable to give another thread, and that ended the endpoint.
TEST(Endpoint, ConnectionsThatCameAndWentLeaveNothingBehind) {
	Endpoint e("came-and-went");
	for (int i = 0; i < 60; ++i) {
		net::Stream s = net::connect_to("127.0.0.1", e.server->port(), 2000);
		ASSERT_TRUE(s.valid()) << i;
	}   // (each closed as it goes, with nothing said)
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (e.server->greeters_kept() > 0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	EXPECT_EQ(e.server->greeters_kept(), 0u);
	// And it still takes a sender.
	EndpointOutput out(e.sender("came-and-went-sender"));
	std::string why;
	EXPECT_TRUE(out.reach(&why)) << why;
}

#ifndef _WIN32
// One computer that holds connections open and says nothing keeps nobody else away.
TEST(Endpoint, OneComputerCannotKeepTheOthersOut) {
	Endpoint e("kept-out");
	std::vector<int> silent;
	for (int i = 0; i < 40; ++i) {
		const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in from{}, to{};
		from.sin_family = to.sin_family = AF_INET;
		::inet_pton(AF_INET, "127.0.0.9", &from.sin_addr);
		::inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
		to.sin_port = htons(e.server->port());
		if (::bind(fd, (const sockaddr*)&from, sizeof from) != 0) GTEST_SKIP() << "no second address of this computer here";
		ASSERT_EQ(::connect(fd, (const sockaddr*)&to, sizeof to), 0);
		silent.push_back(fd);
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	EndpointPlace place;
	std::string why;
	EXPECT_TRUE(endpoint_at("127.0.0.1:" + std::to_string(e.server->port()), (test_files::temp_dir() / "kept-out-sender").generic_string(), place, &why)) << why;
	for (const int fd : silent) ::close(fd);
}
#endif

// An endpoint that has lost this Arietta's key (a full disk, a system that is as it was at every start) asks
// to be paired again, and is: by the figures typed, though this side has a key for it still.
TEST(Endpoint, AnEndpointThatLostTheKeyIsPairedAgain) {
	Endpoint e("lost-key");
	const std::string keys = (test_files::temp_dir() / "lost-key-sender").generic_string();
	std::filesystem::remove(keys);
	std::string why;
	{
		EndpointOutput out(e.sender("lost-key-sender"));
		ASSERT_TRUE(out.reach(&why)) << why;
	}
	const uint16_t port = e.server->port();
	const std::string where = "127.0.0.1:" + std::to_string(port);
	e.server.reset();
	// Its id stays, the sender's line goes.
	{
		std::ifstream in(e.keys);
		std::string line, kept;
		while (std::getline(in, line))
			if (line.find("Test Arietta") == std::string::npos) kept += line + "\n";
		in.close();
		std::ofstream(e.keys) << kept;
	}
	e.start("lost-key", port);
	EndpointPlace place;
	ASSERT_TRUE(endpoint_at(where, keys, place, &why)) << why;
	EXPECT_TRUE(place.paired) << "nobody can know yet";
	{
		EndpointOutput out(e.sender("lost-key-sender", false));
		EXPECT_FALSE(out.reach(&why));
		EXPECT_NE(why.find("pair it with the figures"), std::string::npos) << why;
	}
	ASSERT_TRUE(endpoint_at(where, keys, place, &why)) << why;
	EXPECT_FALSE(place.paired);
	{
		EndpointOutput out(e.sender("lost-key-sender"));
		EXPECT_TRUE(out.reach(&why)) << why;
	}
	ASSERT_TRUE(endpoint_at(where, keys, place, &why)) << why;
	EXPECT_TRUE(place.paired);
	EndpointOutput out(e.sender("lost-key-sender", false));
	EXPECT_TRUE(out.reach(&why)) << why;
}

// Paused at the highest rates, more is on its way than the network's own buffers take: that is no loss.
TEST(Endpoint, ALongPauseAtAHighRateIsNoLoss) {
	Endpoint e("long-pause");
	std::filesystem::remove(test_files::temp_dir() / "long-pause-sender");
	e.heard->manual = true;
	e.heard->capacity = 1 << 20;
	EndpointOutput::Options o = e.sender("long-pause-sender");
	o.answer_ms = 200;
	o.in_flight_seconds = 6;                                        // (as a slower link has it: more than the buffers hold)
	EndpointOutput out(o);
	AudioFormat f = pcm16();
	f.rate = 768000;
	f.pcm = PcmFormat::S32;
	f.bits = 32;
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	const Bytes music = noise(768000 * 8 * 3, 5);                   // three seconds: 18 MB
	std::atomic<bool> abort{false};
	std::thread writes([&] { out.write(music.data(), music.size(), abort); });
	out.set_paused(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.set_paused(false);
	const bool all = wait_for([&] {
		e.heard->play(1 << 20);
		return out.failed() || e.heard->snapshot()[0].heard.size() >= music.size();
	});
	EXPECT_TRUE(all && !out.failed()) << out.last_error();
	abort = true;
	writes.join();
	EXPECT_EQ(e.heard->snapshot()[0].heard, music);
}

// Names and words from the other side are plain text: a line break in a name cannot add a line to
// a keys file (a key of its own making under another endpoint's id), nor an escape reach a terminal.
TEST(Endpoint, WhatTheOtherSideSaysIsPlainText) {
	EXPECT_EQ(wire::plain_text("Living room"), "Living room");
	const std::string kitchen = "K\xc3\xbc" "che \xe6\x9d\xb1\xe4\xba\xac \xf0\x9f\x8e\xb5";
	EXPECT_EQ(wire::plain_text(kitchen), kitchen);
	EXPECT_EQ(wire::plain_text("a\nb\rc\x1b[31md\x7f"), "a b c [31md ");
	EXPECT_EQ(wire::plain_text("\xc2\x9b"), " ");                     // a control character of C1
	EXPECT_EQ(wire::plain_text("\xc0\xaf"), "\xEF\xBF\xBD\xEF\xBF\xBD");  // "/" written long
	EXPECT_EQ(wire::plain_text("\xed\xa0\x80"), "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
	EXPECT_EQ(wire::plain_text("\xe6\x9d"), "\xEF\xBF\xBD\xEF\xBF\xBD");
	// Made plain, a text of bytes that are no letters is three times as long: cut to the limit, at
	// a letter's beginning, so that it reads again as the same.
	{
		wire::Writer w;
		w.text(std::string(10, '\xca'));
		wire::Reader r(w.data());
		const std::string once = r.text(10);
		EXPECT_EQ(once, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
		wire::Writer again;
		again.text(once);
		wire::Reader r2(again.data());
		EXPECT_EQ(r2.text(10), once);
		EXPECT_FALSE(r2.bad());
	}

	const std::string planted = "endpoint 00000000000000000000000000000000 " + std::string(64, 'a') + " planted";
	Endpoint e("evil\n" + planted, 0, "evil");
	std::filesystem::remove(test_files::temp_dir() / "evil-sender");
	EndpointOutput::Options o = e.sender("evil-sender");
	o.name = "sender\nsender 00000000000000000000000000000000 " + std::string(64, 'b') + " planted";
	EndpointOutput out(o);
	std::string why;
	ASSERT_TRUE(out.reach(&why)) << why;
	EXPECT_EQ(out.endpoint_name(), "evil " + planted);
	const auto lines = [](const std::string& file) {
		std::ifstream in(file);
		std::vector<std::string> all;
		for (std::string line; std::getline(in, line);) all.push_back(line);
		return all;
	};
	const std::vector<std::string> mine = lines((test_files::temp_dir() / "evil-sender").generic_string());
	ASSERT_EQ(mine.size(), 2u);
	EXPECT_EQ(mine[1].rfind("endpoint ", 0), 0u);
	EXPECT_NE(mine[1].find(" evil endpoint 0000"), std::string::npos) << mine[1];
	const std::vector<std::string> theirs = lines(e.keys);
	ASSERT_EQ(theirs.size(), 2u);
	EXPECT_NE(theirs[1].find(" sender sender 0000"), std::string::npos) << theirs[1];
}

// Every byte written arrives, in order; where the music is, is what the endpoint has played; a
// jump drops what was on its way; "finished" when the endpoint has played everything.
TEST(Endpoint, EveryByteArrivesAndWhereTheMusicIsIsTheEndpoints) {
	Endpoint e("bytes");
	std::filesystem::remove(test_files::temp_dir() / "bytes-sender");
	e.heard->manual = true;
	e.heard->capacity = 1 << 20;
	EndpointOutput out(e.sender("bytes-sender"));
	const AudioFormat f = pcm16();
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	EXPECT_TRUE(out.path().exact);
	ASSERT_EQ(e.heard->snapshot().size(), 1u);
	EXPECT_TRUE(e.heard->snapshot()[0].format.same_stream_format(f));
	const Bytes first = noise(44100 * 4 / 2, 1);       // half a second
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(first.data(), first.size(), abort));
	EXPECT_EQ(out.written_bytes(), first.size());
	EXPECT_EQ(out.played_bytes(), 0u);
	// The endpoint plays a part: so it says.
	ASSERT_TRUE(wait_for([&] { return e.heard->queued_bytes() >= 40000; }));
	EXPECT_EQ(e.heard->play(40000), 40000u);
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() == 40000; })) << out.played_bytes();
	// Paused: said to the endpoint's output.
	out.set_paused(true);
	ASSERT_TRUE(wait_for([&] { return e.heard->is_paused(); }));
	out.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return !e.heard->is_paused(); }));
	// A jump: what was on its way is dropped, and the new place plays. The endpoint's output is
	// cut by this jump and not before: the first audio of the stream cut it for nothing, so a test
	// that waited for one cut went on before the jump had reached the endpoint, and played the
	// old place itself (on GitHub's runner, 2026-12-13).
	EXPECT_EQ(e.heard->discard_count(), 0);
	out.discard();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	ASSERT_TRUE(wait_for([&] { return e.heard->discard_count() >= 1; }));
	const uint64_t before_jump = e.heard->snapshot()[0].heard.size();
	EXPECT_EQ(before_jump, 40000u);
	const Bytes second = noise(44100 * 4, 2);           // a second
	out.begin_softly();
	ASSERT_TRUE(out.write(second.data(), second.size(), abort));
	out.finish();
	EXPECT_FALSE(out.finished());
	ASSERT_TRUE(wait_for([&] {
		e.heard->play(4096);
		return out.finished();
	})) << out.played_bytes();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	const Bytes heard = e.heard->snapshot()[0].heard;
	ASSERT_EQ(heard.size(), 40000u + second.size());
	EXPECT_TRUE(std::equal(first.begin(), first.begin() + 40000, heard.begin()));
	EXPECT_TRUE(std::equal(second.begin(), second.end(), heard.begin() + 40000));
	{
		std::lock_guard lock(e.heard->mutex);
		EXPECT_EQ(e.heard->soft_starts, 1);
	}
	// The volume, at the endpoint's output.
	EXPECT_TRUE(out.set_gain(0.5));
	ASSERT_TRUE(wait_for([&] { return e.heard->gain_now() == 0.5; }));
	// The path is the endpoint's, with the way there named.
	EXPECT_NE(out.path().text.find("Arietta's endpoint \"bytes\" over the network, every byte checked on arrival"), std::string::npos) << out.path().text;
	EXPECT_EQ(out.capabilities().name, "Test DAC");
	EXPECT_EQ(out.capabilities().dsd_rates, std::vector<uint32_t>{2822400});
	out.close();
	ASSERT_TRUE(wait_for([&] { return !e.heard->snapshot_open(); }));
}

// A sender's audio connection comes the moment it reads its welcome, before the endpoint has
// begun the session: it is taken all the same. Until 2026-12-13 the session was set only after
// the welcome went out, and on a busy machine the audio connection came first and was refused
// with "no such session" (the app's test failed so on GitHub's runner).
TEST(Endpoint, TheAudioConnectionMayComeBeforeTheSessionHasBegun) {
	Endpoint e("early", 0, {}, 400);
	std::filesystem::remove(test_files::temp_dir() / "early-sender");
	e.heard->manual = true;
	e.heard->capacity = 1 << 20;
	EndpointOutput out(e.sender("early-sender"));
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const Bytes some = noise(4000, 3);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(some.data(), some.size(), abort));
	ASSERT_TRUE(wait_for([&] { return e.heard->queued_bytes() >= some.size(); }));
	EXPECT_EQ(e.heard->play(some.size()), some.size());
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_FALSE(e.told("no such session"));
	out.close();
}

// A player playing to the endpoint: every sample of the files, tracks announced as the endpoint
// plays them, a seek that lands where it should.
TEST(Endpoint, APlayerPlaysEverySampleThroughIt) {
	Endpoint e("player");
	std::filesystem::remove(test_files::temp_dir() / "player-sender");
	std::mt19937 rng(7);
	std::vector<Bytes> audio;
	std::vector<TrackRef> refs;
	for (int i = 0; i < 3; ++i) {
		Bytes a((size_t)(44100 * 0.6) * 4);
		for (auto& b : a) b = (uint8_t)rng();
		refs.push_back({test_files::write_file("endpoint-player-" + std::to_string(i) + ".wav", test_files::wav(2, 44100, 16, a))});
		audio.push_back(std::move(a));
	}
	Player player(std::make_unique<EndpointOutput>(e.sender("player-sender")));
	std::mutex mutex;
	std::vector<NowPlaying> now;
	PlayerEvents events;
	events.on_track = [&](const NowPlaying& np) {
		std::lock_guard lock(mutex);
		now.push_back(np);
	};
	player.set_events(std::move(events));
	std::thread t([&] { player.run(refs); });
	t.join();
	const auto streams = e.heard->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	Bytes all;
	for (const Bytes& a : audio) all.insert(all.end(), a.begin(), a.end());
	ASSERT_EQ(streams[0].heard.size(), all.size());
	EXPECT_TRUE(streams[0].heard == all);
	std::lock_guard lock(mutex);
	ASSERT_EQ(now.size(), 3u);
	EXPECT_NE(now[0].output_path.find("on Arietta's endpoint \"player\""), std::string::npos) << now[0].output_path;
	EXPECT_TRUE(now[0].exact);
}

// The endpoint's output fails: said in its words; one that may be opened again is.
TEST(Endpoint, WhatGoesWrongAtTheEndpointIsSaid) {
	Endpoint e("failing");
	std::filesystem::remove(test_files::temp_dir() / "failing-sender");
	EndpointOutput out(e.sender("failing-sender"));
	std::string why;
	{
		std::lock_guard lock(e.heard->mutex);
		e.heard->refuse_all = true;
	}
	EXPECT_FALSE(out.open(pcm16(), &why));
	EXPECT_NE(why.find("the test output says no"), std::string::npos) << why;
	{
		std::lock_guard lock(e.heard->mutex);
		e.heard->refuse_all = false;
	}
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const Bytes b = noise(17640, 3);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(b.data(), b.size(), abort));
	e.heard->fail_for_now();
	ASSERT_TRUE(wait_for([&] { return out.failed(); }));
	EXPECT_TRUE(out.can_retry());
	out.close();
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	EXPECT_FALSE(out.failed());
}

// The endpoint goes (switched off): the output fails so that it may be opened again, and opened
// again when the endpoint is back, it plays.
TEST(Endpoint, AnEndpointThatGoesAndComesBack) {
	Endpoint e("going");
	std::filesystem::remove(test_files::temp_dir() / "going-sender");
	EndpointOutput out(e.sender("going-sender"));
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const uint16_t port = e.server->port();
	e.server.reset();
	ASSERT_TRUE(wait_for([&] { return out.failed(); }));
	EXPECT_TRUE(out.can_retry());
	EXPECT_NE(out.last_error().find("\"going\""), std::string::npos) << out.last_error();
	out.close();
	EXPECT_FALSE(out.open(pcm16(), &why));
	e.start("going", port);
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const Bytes b = noise(17640, 4);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(b.data(), b.size(), abort));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }));
	EXPECT_EQ(e.heard->snapshot().back().heard, b);
}

// The volume set while there is no connection to the endpoint is there when it plays again: the
// endpoint has a new output for each connection, at full volume until it is told otherwise. In the
// player's order of calls (its abilities, the volume, then the stream), first by themselves, then
// by the player when the endpoint is back only at the second try: the music came back at full
// level, with the volume shown turned down (the audit of 2026-12-24).
TEST(Endpoint, TheVolumeIsThereAfterTheEndpointCameBack) {
	{
		Endpoint e("came-back");
		std::filesystem::remove(test_files::temp_dir() / "came-back-sender");
		EndpointOutput::Options o = e.sender("came-back-sender");
		o.answer_ms = 1000;
		EndpointOutput out(o);
		std::string why;
		out.capabilities();
		EXPECT_TRUE(out.set_gain(0.03));
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		EXPECT_TRUE(wait_for([&] { return e.heard->gain_now() == 0.03; }, 1000)) << e.heard->gain_now();
		const uint16_t port = e.server->port();
		e.server.reset();
		ASSERT_TRUE(wait_for([&] { return out.failed(); }));
		out.close();
		EXPECT_TRUE(out.capabilities().rates.empty());                 // away
		EXPECT_TRUE(out.set_gain(0.02));
		e.start("came-back", port);
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		EXPECT_TRUE(wait_for([&] { return e.heard->gain_now() == 0.02; }, 1000)) << e.heard->gain_now();
		// And full volume after that is full volume.
		EXPECT_TRUE(out.set_gain(1.0));
		EXPECT_TRUE(wait_for([&] { return e.heard->gain_now() == 1.0; }, 1000)) << e.heard->gain_now();
	}
	{
		Endpoint e("as-loud");
		std::filesystem::remove(test_files::temp_dir() / "as-loud-sender");
		Between between(e.server->port());
		EndpointOutput::Options o = e.sender("as-loud-sender");
		o.port = between.port();
		o.answer_ms = 1000;
		Player player(std::make_unique<EndpointOutput>(o));
		std::mutex mutex;
		std::string said;
		PlayerEvents events;
		events.on_error = [&](const std::string& s) {
			std::lock_guard lock(mutex);
			said += "\n" + s;
		};
		player.set_events(events);
		player.set_volume_db(-30);
		const std::string file = test_files::write_file("as-loud.wav", test_files::wav(2, 44100, 16, noise(44100 * 4 * 10, 9)));
		std::thread plays([&] { player.run({TrackRef{file}}); });
		const auto streams = [&] { return e.heard->snapshot().size(); };
		const auto quiet = [&] { return std::abs(e.heard->gain_now() - 0.0316) < 0.0001 && e.heard->written_bytes() > 0; };
		EXPECT_TRUE(wait_for([&] { return streams() == 1 && quiet(); }));
		for (const int unanswered : {0, 1}) {
			const size_t before = streams();
			const int came = between.came();
			between.cut(unanswered);
			EXPECT_TRUE(wait_for([&] { return streams() > before && e.heard->written_bytes() > 0; }, 20000));
			EXPECT_GE(between.came(), came + 2 + unanswered);
			EXPECT_TRUE(wait_for(quiet, 1000)) << "came back at " << e.heard->gain_now() << " after " << unanswered << " try or tries, the player at " << player.volume_db() << " dB";
		}
		player.stop();
		plays.join();
		EXPECT_EQ(said, "");
	}
}

// A second Arietta takes the endpoint over: the first is told so, in words, and does not try again.
TEST(Endpoint, AnotherAriettaTakesItOver) {
	Endpoint e("shared");
	std::filesystem::remove(test_files::temp_dir() / "shared-first");
	std::filesystem::remove(test_files::temp_dir() / "shared-second");
	EndpointOutput first(e.sender("shared-first"));
	std::string why;
	ASSERT_TRUE(first.open(pcm16(), &why)) << why;
	EndpointOutput::Options o = e.sender("shared-second");
	o.name = "Kitchen Arietta";
	EndpointOutput second(o);
	ASSERT_TRUE(second.open(pcm16(), &why)) << why;
	ASSERT_TRUE(wait_for([&] { return first.failed(); }));
	EXPECT_FALSE(first.can_retry());
	EXPECT_NE(first.last_error().find("Another Arietta, \"Kitchen Arietta\", plays to this endpoint now"), std::string::npos) << first.last_error();
	const Bytes b = noise(17640, 5);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(second.write(b.data(), b.size(), abort));
	second.finish();
	ASSERT_TRUE(wait_for([&] { return second.finished(); }));
}

namespace {

// A session with an endpoint, the protocol spoken by hand: for what no Arietta of today sends (or one
// of before did). With the key a pairing gave.
struct ByHand {
	net::Stream control, audio;
	std::unique_ptr<endpoint::Inbox> control_in, audio_in;
	endpoint::Id self{}, session{};
	endpoint::Key key{};
	endpoint::Message m;

	static bool challenge(endpoint::Inbox& in, endpoint::Nonce& nonce) {
		endpoint::Message m;
		if (in.next(m, 2000) != endpoint::Inbox::Got::Message || m.kind != endpoint::Kind::Challenge) return false;
		wire::Reader r(m.body);
		r.u16();
		endpoint::Id id;
		r.bytes(id.data(), id.size());
		r.text();
		r.bytes(nonce.data(), nonce.size());
		return !r.bad();
	}
	// Paired as an Arietta whose keys file has this name, and in.
	void begin(Endpoint& e, const std::string& keys_name) {
		const auto keys_file = test_files::temp_dir() / keys_name;
		std::filesystem::remove(keys_file);
		{
			EndpointOutput out(e.sender(keys_name));
			std::string why;
			ASSERT_TRUE(out.reach(&why)) << why;
		}
		{
			std::ifstream in(keys_file);
			std::string what, a, b;
			in >> what >> a;
			ASSERT_TRUE(endpoint::id_from_text(a, self));
			in >> what >> a >> b;
			ASSERT_TRUE(endpoint::key_from_text(b, key));
		}
		control = net::connect_to("127.0.0.1", e.server->port(), 2000);
		control_in = std::make_unique<endpoint::Inbox>(control);
		endpoint::Nonce theirs{};
		ASSERT_TRUE(challenge(*control_in, theirs));
		const endpoint::Nonce mine = endpoint::random_nonce();
		{
			wire::Writer w;
			w.u16(endpoint::kVersion);
			w.bytes(self.data(), self.size());
			w.bytes(mine.data(), mine.size());
			const Digest p = endpoint::proof(key, "control", theirs);
			w.bytes(p.data(), p.size());
			ASSERT_TRUE(endpoint::send(control, endpoint::Kind::Control, w, 2000));
		}
		ASSERT_EQ(control_in->next(m, 2000), endpoint::Inbox::Got::Message);
		ASSERT_EQ(m.kind, endpoint::Kind::Welcome);
		{
			wire::Reader r(m.body);
			Digest shown;
			r.bytes(shown.data(), shown.size());
			EXPECT_TRUE(same_digest(shown, endpoint::proof(key, "endpoint", mine)));
			r.bytes(session.data(), session.size());
		}
		audio = net::connect_to("127.0.0.1", e.server->port(), 2000);
		audio_in = std::make_unique<endpoint::Inbox>(audio);
		ASSERT_TRUE(challenge(*audio_in, theirs));
		{
			wire::Writer w;
			w.u16(endpoint::kVersion);
			w.bytes(session.data(), session.size());
			w.bytes(mine.data(), mine.size());
			const Digest p = endpoint::proof(key, "audio", theirs, &session);
			w.bytes(p.data(), p.size());
			ASSERT_TRUE(endpoint::send(audio, endpoint::Kind::Audio, w, 2000));
		}
		ASSERT_EQ(audio_in->next(m, 2000), endpoint::Inbox::Got::Message);
		ASSERT_EQ(m.kind, endpoint::Kind::Welcome);
	}
	void asks_for(uint32_t stream, const AudioFormat& f) {
		wire::Writer w;
		w.u32(stream);
		endpoint::put(w, f);
		w.f64(1.0);
		w.u32(1);
		ASSERT_TRUE(endpoint::send(audio, endpoint::Kind::Open, w, 2000));
	}
	bool is_opened() {
		for (int i = 0; i < 50; ++i)
			if (control_in->next(m, 100) == endpoint::Inbox::Got::Message && m.kind == endpoint::Kind::Opened) return true;
		return false;
	}
};

double opened_at(const Endpoint& e) {
	const auto streams = e.heard->snapshot();
	return streams.empty() ? -1 : streams.back().gain;
}

}  // namespace

// The volume a stream begins at comes with it. The control connection, which carries the changes, may be
// slower than the audio's, or the other way round: a stream begins at the volume that was set last, never at another,
// and waits for nothing.
TEST(Endpoint, AStreamBeginsAtTheVolumeThatIsSet) {
	Endpoint e("volume-first");
	std::filesystem::remove(test_files::temp_dir() / "volume-first-sender");
	Between between(e.server->port());
	EndpointOutput::Options o = e.sender("volume-first-sender");
	o.port = between.port();
	EndpointOutput out(o);
	std::string why;
	ASSERT_TRUE(out.reach(&why)) << why;
	for (const double gain : {0.03, 0.0, 0.5}) {
		SCOPED_TRACE(gain);
		// What the control connection has to say is on its way.
		between.hold(0);
		EXPECT_TRUE(out.set_gain(gain));
		const auto from = std::chrono::steady_clock::now();
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), 1.0) << "it was waited for";
		EXPECT_EQ(opened_at(e), gain);
		between.hold(-1);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		EXPECT_EQ(e.heard->gain_now(), gain) << "an older one came behind it";
		// The stream is on its way, and what is set meanwhile is there before it.
		between.hold(1);
		std::thread opening([&] { EXPECT_TRUE(out.open(pcm16(48000), &why)) << why; });
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		EXPECT_TRUE(out.set_gain(gain / 2));
		EXPECT_TRUE(wait_for([&] { return e.heard->gain_now() == gain / 2; }, 1000));
		between.hold(-1);
		opening.join();
		EXPECT_EQ(opened_at(e), gain / 2);
	}
}

// A pause that comes by the control connection after the next stream has begun was not asked of that one.
TEST(Endpoint, APauseIsForTheStreamItWasAskedOf) {
	Endpoint e("late-pause");
	std::filesystem::remove(test_files::temp_dir() / "late-pause-sender");
	Between between(e.server->port());
	EndpointOutput::Options o = e.sender("late-pause-sender");
	o.port = between.port();
	EndpointOutput out(o);
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	out.set_paused(true);
	EXPECT_TRUE(wait_for([&] { return e.heard->is_paused(); }));
	out.set_paused(false);
	EXPECT_TRUE(wait_for([&] { return !e.heard->is_paused(); }));
	between.hold(0);
	out.set_paused(true);
	out.close();
	ASSERT_TRUE(out.open(pcm16(48000), &why)) << why;
	between.hold(-1);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	EXPECT_FALSE(e.heard->is_paused());
	const Bytes audio = noise(192000, 7);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	EXPECT_TRUE(wait_for([&] { return out.finished(); }, 4000));
}

// An output may count what goes to its device (DSD over PCM: four bytes for two of DSD): the place told is
// that of what was sent.
TEST(Endpoint, ThePlaceIsInWhatWasSentWhateverTheOutputCounts) {
	Endpoint e("counts");
	std::filesystem::remove(test_files::temp_dir() / "counts-sender");
	e.heard->manual = true;
	e.heard->counts_dsd = 2;
	EndpointOutput out(e.sender("counts-sender"));
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	dsd.bits = 1;
	std::string why;
	ASSERT_TRUE(out.open(dsd, &why)) << why;
	const Bytes audio = noise(705600, 9);          // a second
	std::atomic<bool> abort{false};
	std::thread writing([&] {
		EXPECT_TRUE(out.write(audio.data(), audio.size(), abort));
		out.finish();
	});
	uint64_t played = 0;
	for (const uint64_t to : {100000u, 352800u, 705600u}) {
		ASSERT_TRUE(wait_for([&] { played += e.heard->play(to - played); return played == to; })) << played;
		EXPECT_TRUE(wait_for([&] { return out.played_bytes() == to; }, 2000)) << out.played_bytes() << " of " << to;
		std::this_thread::sleep_for(std::chrono::milliseconds(120));
		EXPECT_EQ(out.played_bytes(), to);
	}
	writing.join();
	EXPECT_TRUE(wait_for([&] { return out.finished(); }));
	std::lock_guard lock(e.heard->mutex);
	EXPECT_TRUE(e.heard->streams.back().heard == audio);
}

// What an output turned away it lists no more, and that is known here at once: the next form is chosen by it.
TEST(Endpoint, WhatItsOutputTurnedAwayIsKnownAtOnce) {
	Endpoint e("turned-away");
	std::filesystem::remove(test_files::temp_dir() / "turned-away-sender");
	EndpointOutput out(e.sender("turned-away-sender"));
	EXPECT_EQ(out.capabilities().rates, (std::vector<uint32_t>{44100, 48000, 96000}));
	{
		std::lock_guard lock(e.heard->mutex);
		e.heard->refuse_all = true;
		e.heard->caps.rates = {44100, 48000};
		e.heard->caps.refusals = {{24, 2, 48000}};
	}
	std::string why;
	EXPECT_FALSE(out.open(pcm16(96000), &why));
	const DeviceCaps now = out.capabilities();
	EXPECT_EQ(now.rates, (std::vector<uint32_t>{44100, 48000}));
	EXPECT_TRUE(now.refuses(24, 2, 48000));
	EXPECT_FALSE(now.refuses(16, 2, 48000));
}

// An Arietta before 1.0.0 told the volume without a word of whether it was on its way, so that nobody could say
// at what volume a stream would begin: the two do not play together, and each side says in words what to do.
TEST(Endpoint, AnotherReleasesProtocolIsRefusedInWords) {
	Endpoint e("releases");
	{
		net::Stream older = net::connect_to("127.0.0.1", e.server->port(), 2000);
		endpoint::Inbox in(older);
		endpoint::Nonce theirs{};
		ASSERT_TRUE(ByHand::challenge(in, theirs));
		wire::Writer w;
		w.u16(1);
		w.bytes(theirs.data(), theirs.size());
		ASSERT_TRUE(endpoint::send(older, endpoint::Kind::Control, w, 2000));
		endpoint::Message m;
		ASSERT_EQ(in.next(m, 2000), endpoint::Inbox::Got::Message);
		ASSERT_EQ(m.kind, endpoint::Kind::Refused);
		wire::Reader r(m.body);
		EXPECT_EQ(r.text(), "This endpoint is of a newer release of Arietta than the one that plays to it: put the newer one there too.");
	}
	for (const uint16_t version : {1, 3}) {
		SCOPED_TRACE(version);
		net::Listener listener;
		std::string why;
		ASSERT_TRUE(listener.listen(0, &why, true)) << why;
		const auto answers = [&] {
			net::Stream s = listener.accept(3000);
			wire::Writer w;
			w.u16(version);
			if (version == 1) {
				w.bytes(e.server->id().data(), 16);
				w.text("Study");
				w.bytes(endpoint::random_nonce().data(), 32);
			}
			endpoint::send(s, endpoint::Kind::Challenge, w, 2000);
			s.finish(500);
		};
		std::thread other(answers);
		EndpointOutput::Options o = e.sender("releases-sender");
		o.port = listener.port();
		EXPECT_FALSE(EndpointOutput(o).open(pcm16(), &why));
		EXPECT_NE(why.find(version == 1 ? "of an older release than this Arietta" : "of a newer release than this Arietta"), std::string::npos) << why;
		other.join();
		EndpointPlace place;
		std::thread again(answers);
		EXPECT_FALSE(endpoint_at("127.0.0.1:" + std::to_string(listener.port()), o.keys_file, place, &why));
		EXPECT_TRUE(place.other_release);
		again.join();
	}
}

// The end of the audio is something to come through as well: where it does not, the player is not kept waiting
// at the end of the last song for ever. In a pause it waits as long as somebody likes.
TEST(Endpoint, AnEndThatDoesNotComeThroughIsNotWaitedForForEver) {
	Endpoint e("no-end");
	std::filesystem::remove(test_files::temp_dir() / "no-end-sender");
	Between between(e.server->port());
	EndpointOutput::Options o = e.sender("no-end-sender");
	o.port = between.port();
	o.stalled_ms = 1000;
	EndpointOutput out(o);
	std::string why;
	const Bytes b = noise(17640, 23);
	std::atomic<bool> abort{false};
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	ASSERT_TRUE(out.write(b.data(), b.size(), abort));
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() == b.size(); }));
	between.hold(1);
	out.set_paused(true);
	out.finish();
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_FALSE(out.finished());
	out.set_paused(false);
	EXPECT_TRUE(wait_for([&] { return out.failed(); }, 4000)) << "it is waited for for ever";
	EXPECT_TRUE(out.can_retry());
	EXPECT_EQ(out.played_bytes(), b.size());
}

// A session that is given up ends on both sides: the endpoint lets go of its device, and opens nothing that was
// asked of it before. Whatever the listener does meanwhile (a jump, another format), what did not come through stays known.
TEST(Endpoint, ASessionThatIsGivenUpEndsOnBothSides) {
	const auto seconds = [](const std::function<void()>& what) {
		const auto from = std::chrono::steady_clock::now();
		what();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
	};
	const Bytes b = noise(44100 * 4, 24);
	for (const bool jump : {true, false}) {
		SCOPED_TRACE(jump ? "a jump to another format" : "closed");
		Endpoint e("given-up");
		std::filesystem::remove(test_files::temp_dir() / "given-up-sender");
		Between between(e.server->port());
		EndpointOutput::Options o = e.sender("given-up-sender");
		o.port = between.port();
		EndpointOutput out(o);
		std::string why;
		std::atomic<bool> abort{false};
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		ASSERT_TRUE(out.write(b.data(), 17640, abort));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() == 17640; }));
		between.hold(1);
		ASSERT_TRUE(out.write(b.data(), b.size() / 4, abort));
		std::this_thread::sleep_for(std::chrono::milliseconds(2500));
		if (jump) {
			out.discard();
			out.close();
			EXPECT_LT(seconds([&] { EXPECT_TRUE(out.open(pcm16(48000), &why)) << why; }), 3.0);
			EXPECT_EQ(e.heard->snapshot().back().format.rate, 48000u);
			ASSERT_TRUE(out.write(b.data(), 17640, abort));
			EXPECT_TRUE(wait_for([&] { return out.played_bytes() == 17640; }));
		} else {
			out.close();
			EXPECT_TRUE(wait_for([&] { return !e.heard->snapshot_open() && !e.server->busy(); }, 3000)) << "the endpoint holds its device for nobody";
		}
		const size_t streams = e.heard->snapshot().size();
		between.hold(-1);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		EXPECT_EQ(e.heard->snapshot().size(), streams);
	}
	{
		// Asked to open a stream, of which nothing comes through.
		Endpoint e("unopened");
		std::filesystem::remove(test_files::temp_dir() / "unopened-sender");
		Between between(e.server->port());
		EndpointOutput::Options o = e.sender("unopened-sender");
		o.port = between.port();
		o.stalled_ms = 1000;
		EndpointOutput out(o);
		std::string why;
		ASSERT_TRUE(out.reach(&why)) << why;
		between.hold(1);
		EXPECT_LT(seconds([&] { EXPECT_FALSE(out.open(pcm16(), &why)); }), 4.0);
		EXPECT_NE(why.find("does not come through"), std::string::npos) << why;
		between.hold(-1);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		EXPECT_FALSE(e.heard->snapshot_open()) << "opened there for nobody";
		// (What was held back may arrive a moment before the end of its connection: opened and closed again then, as
		// under Wine now and then, with nothing played.)
		for (const auto& stream : e.heard->snapshot()) EXPECT_TRUE(stream.heard.empty());
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	}
}

// What is asked of the endpoint and given up here (the listener asks for something else) keeps nothing waiting that
// is asked afterwards.
TEST(Endpoint, AQuestionThatIsGivenUpCostsTheNextNothing) {
	Endpoint e("given-up-question");
	std::filesystem::remove(test_files::temp_dir() / "given-up-question-sender");
	EndpointOutput out(e.sender("given-up-question-sender"));
	std::string why;
	ASSERT_TRUE(out.reach(&why)) << why;
	std::this_thread::sleep_for(std::chrono::milliseconds(2050));      // (what it said of itself is asked anew then)
	for (int i = 0; i < 3; ++i) {
		out.set_gain(0.5 / (i + 1));
		{
			const std::atomic<bool> asked{true};
			const net::GiveUp give_up(asked);
			EXPECT_FALSE(out.open(pcm16(), &why));
			out.capabilities();
		}
		const auto from = std::chrono::steady_clock::now();
		EXPECT_TRUE(out.open(pcm16(), &why)) << why;
		EXPECT_EQ(opened_at(e), 0.5 / (i + 1));
		EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), 1.0);
		out.close();
	}
}

// Endpoints paired in the same moment are all kept, whoever writes the keys first.
TEST(Endpoint, EndpointsPairedAtOnceAreAllKept) {
	std::vector<std::unique_ptr<Endpoint>> all;
	for (int i = 0; i < 8; ++i) all.push_back(std::make_unique<Endpoint>("at-once-" + std::to_string(i)));
	for (int round = 0; round < 5; ++round) {
		std::filesystem::remove(test_files::temp_dir() / "at-once-sender");
		std::vector<std::thread> pairing;
		for (const auto& e : all)
			pairing.emplace_back([&e] {
				EndpointOutput out(e->sender("at-once-sender"));
				std::string why;
				EXPECT_TRUE(out.reach(&why)) << why;
			});
		for (std::thread& t : pairing) t.join();
		for (const auto& e : all) {
			EndpointPlace place;
			std::string why;
			ASSERT_TRUE(endpoint_at("127.0.0.1:" + std::to_string(e->server->port()), e->sender("at-once-sender").keys_file, place, &why)) << why;
			EXPECT_TRUE(place.paired) << e->keys;
		}
	}
}

// Several Ariettas that come in the same moment take the endpoint one after the other: each is let in, or hears in
// words who plays to it now, and the last of them plays.
TEST(Endpoint, AriettasThatComeAtOnceTakeItOneAfterTheOther) {
	Endpoint e("crowd", 0, {}, 20);
	std::vector<std::unique_ptr<EndpointOutput>> all;
	for (int i = 0; i < 4; ++i) {
		std::filesystem::remove(test_files::temp_dir() / ("crowd-" + std::to_string(i)));
		EndpointOutput::Options o = e.sender("crowd-" + std::to_string(i));
		o.name = "Arietta " + std::to_string(i);
		all.push_back(std::make_unique<EndpointOutput>(o));
		std::string why;
		ASSERT_TRUE(all.back()->reach(&why)) << why;
	}
	for (int round = 0; round < 10; ++round) {
		std::vector<std::string> said(all.size());
		std::vector<std::thread> coming;
		for (size_t i = 0; i < all.size(); ++i) coming.emplace_back([&, i] { all[i]->open(pcm16(), &said[i]); });
		for (std::thread& t : coming) t.join();
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		int in = 0;
		for (size_t i = 0; i < all.size(); ++i) {
			const bool plays = all[i]->is_open() && !all[i]->failed();
			in += plays;
			const std::string words = said[i].empty() ? all[i]->last_error() : said[i];
			if (!plays) EXPECT_TRUE(words.find("plays to this endpoint now") != std::string::npos || words.find("no such session") != std::string::npos) << words;
		}
		EXPECT_EQ(in, 1) << round;
		for (const auto& out : all) out->close();
	}
}

// The endpoint is there and answers, and the audio does not come through to it: said after a while
// (never while it is paused), and what the listener asks meanwhile is carried out at once.
TEST(Endpoint, AudioThatDoesNotComeThroughIsNotWaitedForForEver) {
	const Bytes music = noise(44100 * 4 * 4, 21);
	{
		Endpoint e("stalled");
		std::filesystem::remove(test_files::temp_dir() / "stalled-sender");
		Between between(e.server->port());
		EndpointOutput::Options o = e.sender("stalled-sender");
		o.port = between.port();
		o.stalled_ms = 1500;
		EndpointOutput out(o);
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		std::atomic<bool> abort{false};
		ASSERT_TRUE(out.write(music.data(), 40000, abort));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() == 40000; }));
		// Nothing waits: no loss, however long. Nor in a pause.
		between.hold(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		EXPECT_FALSE(out.failed()) << out.last_error();
		out.set_paused(true);
		ASSERT_TRUE(out.write(music.data(), 40000, abort));
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		EXPECT_FALSE(out.failed()) << out.last_error();
		out.set_paused(false);
		std::thread writing([&] { EXPECT_FALSE(out.write(music.data(), music.size(), abort)); });
		const bool lost = wait_for([&] { return out.failed(); }, 5000);
		EXPECT_TRUE(lost) << "it is waited for for ever";
		if (!lost) abort = true;
		writing.join();
		if (lost) {
			EXPECT_TRUE(out.can_retry());
			EXPECT_NE(out.last_error().find("does not come through"), std::string::npos) << out.last_error();
		}
		// And it is opened again, by connections of its own.
		out.close();
		between.hold(-1);
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		ASSERT_TRUE(out.write(music.data(), 40000, abort));
		out.finish();
		EXPECT_TRUE(wait_for([&] { return out.finished(); }));
	}
	{
		// "Stop" and another track, asked while the player hands audio over to nobody.
		Endpoint e("stopped");
		std::filesystem::remove(test_files::temp_dir() / "stopped-sender");
		Between between(e.server->port());
		EndpointOutput::Options o = e.sender("stopped-sender");
		o.port = between.port();
		Session session(std::make_unique<EndpointOutput>(o), {});
		std::vector<QueueItem> queue(2);
		for (int i = 0; i < 2; ++i) {
			queue[(size_t)i].ref = {test_files::write_file("stalled-" + std::to_string(i) + ".wav", test_files::wav(2, 44100, 16, noise(44100 * 4 * 20, 30 + (unsigned)i)))};
			queue[(size_t)i].title = i == 0 ? "first" : "second";
		}
		{
			std::lock_guard lock(e.heard->mutex);
			e.heard->manual = true;
			e.heard->capacity = 200000;
		}
		session.play(queue);
		ASSERT_TRUE(wait_for([&] {
			e.heard->play(4000);
			return session.state().playing && session.state().position > 0.1;
		}));
		between.hold(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));      // (all that fits has been handed over)
		const auto took = [&](const std::function<void()>& what, const std::function<bool()>& done) {
			const auto from = std::chrono::steady_clock::now();
			what();
			EXPECT_TRUE(wait_for(done, 6000));
			return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
		};
		EXPECT_LT(took([&] { session.halt(); }, [&] { return !session.state().playing; }), 1.0) << "\"stop\" was kept waiting";
		between.hold(-1);
		{
			std::lock_guard lock(e.heard->mutex);
			e.heard->manual = false;
		}
		EXPECT_LT(took([&] { session.play_entry(session.state().queue[1].id); }, [&] { return session.state().playing && session.state().current == 1; }), 3.0);
	}
}

// The keys of both sides are written for their owner alone, through no link that lies there, and a
// file that cannot be read is not written over as if there were none.
TEST(Endpoint, TheKeysAreWrittenForTheirOwnerAlone) {
	const auto dir = test_files::temp_dir() / "keys-files";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);
	const auto other = dir / "somebody-elses", file = dir / "keys";
	{
		std::ofstream(other) << "theirs";
	}
	std::error_code ec;
	std::filesystem::create_symlink(other, dir / "keys.writing", ec);
	std::string text;
	EXPECT_TRUE(endpoint::read_keys_file(file.generic_string(), text));
	EXPECT_EQ(text, "");
	ASSERT_TRUE(endpoint::write_keys_file(file.generic_string(), "endpoint one\n"));
	ASSERT_TRUE(endpoint::write_keys_file(file.generic_string(), "endpoint two\n"));
	ASSERT_TRUE(endpoint::read_keys_file(file.generic_string(), text));
	EXPECT_EQ(text, "endpoint two\n");
	std::ifstream in(other);
	std::string left;
	in >> left;
	EXPECT_EQ(left, "theirs");
	size_t there = 0;
	for (const auto& entry : std::filesystem::directory_iterator(dir)) there += entry.path().filename() != "keys.writing";
	EXPECT_EQ(there, 2u) << "something was left behind";
#ifndef _WIN32
	EXPECT_EQ((int)(std::filesystem::status(file).permissions() & std::filesystem::perms::mask), 0600);
	// What cannot be read (here a folder) stays as it is, and says so.
	std::filesystem::create_directories(dir / "no-file");
	EXPECT_FALSE(endpoint::read_keys_file((dir / "no-file").generic_string(), text));
	endpoint::Server::Options o;
	o.only_here = true;
	o.keys_file = (dir / "no-file").generic_string();
	endpoint::Server server(o);
	std::string why;
	EXPECT_FALSE(server.start(&why));
	EXPECT_NE(why.find("cannot be read"), std::string::npos) << why;
	EndpointOutput::Options to;
	to.host = "127.0.0.1";
	to.keys_file = o.keys_file;
	EXPECT_FALSE(EndpointOutput(to).reach(&why));
	EXPECT_NE(why.find("cannot be read"), std::string::npos) << why;
#endif
}

// Audio that arrives otherwise than it was sent is not played: each piece's check is its own.
// (The protocol spoken by hand, with the key a pairing gave.)
TEST(Endpoint, AudioThatArrivesDamagedIsNotPlayed) {
	Endpoint e("damaged");
	ByHand arietta;
	ASSERT_NO_FATAL_FAILURE(arietta.begin(e, "damaged-sender"));
	arietta.asks_for(1, pcm16());
	ASSERT_TRUE(arietta.is_opened());
	net::Stream& audio = arietta.audio;
	endpoint::Inbox& control_in = *arietta.control_in;
	endpoint::Message m;
	// A piece whose check is not its own, then one whose check is.
	const Bytes piece = noise(4096, 6);
	for (const bool spoilt : {true, false}) {
		wire::Writer w;
		w.u32(1);
		w.u32(crc32_of(piece.data(), piece.size()) ^ (spoilt ? 1u : 0u));
		w.bytes(piece.data(), piece.size());
		endpoint::send(audio, endpoint::Kind::Samples, w, 2000);
	}
	ASSERT_TRUE(wait_for([&] { return e.told("arrived damaged"); }));
	// The session ends there: nothing of it was played, and the sender's connection is let go of.
	bool gone = false;
	for (int i = 0; i < 100 && !gone; ++i) gone = control_in.next(m, 50) == endpoint::Inbox::Got::Gone;
	EXPECT_TRUE(gone);
	EXPECT_TRUE(e.heard->snapshot()[0].heard.empty());
}
