// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Google Cast device for the tests (cast.h): it takes an encrypted connection, speaks the
// Cast protocol (connections, pings both ways, its media player started, the media orders),
// and plays what it is told to play by way of a stand-in network player (fake_renderer.h),
// which it tells in UPnP's words. So everything that player can be made to do wrong, a Cast
// device can too, and what it fetched is there to be looked at.
//
// It notes the orders it was given (`orders()`: "CONNECT receiver-0", "LAUNCH", "LOAD
// audio/wav", "PAUSE" ...) and what no sender should do to it (`faults()`: being told to set
// its volume, a ping left unanswered). It runs on this computer alone and makes no sound.
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/cast.h"
#include "engine/json_lite.h"
#include "engine/net.h"
#include "engine/tls_stream.h"
#include "engine/upnp.h"
#include "fake_renderer.h"

namespace fake {

struct CastWays {
	RendererWays player;
	bool launches = true;                          // starts its media player when asked
	int launch_ms = 0;                             // ... and takes so long about it, saying it has none meanwhile
	std::string refuses;                           // a kind of audio whose LOAD it refuses ("audio/wav")
	int ping_ms = 300;                             // how often it pings the sender
	bool closes_after_load = false;                // its media player is closed a while after the first LOAD (another phone took it)
	int closes_after_ms = 400;
};

class Cast {
public:
	explicit Cast(CastWays ways = {}) : ways_(std::move(ways)), player_(ways_.player) {
		arietta::TlsStream::make_certificate(certificate_, key_);
		transport_ = player_.player().transport;
		kind_ = player_.player().transport_kind;
		listener_.listen(0, nullptr, true);
		server_ = std::thread([this] { serve(); });
	}
	~Cast() {
		stop_ = true;
		if (server_.joinable()) server_.join();
		listener_.close();
	}
	Cast(const Cast&) = delete;
	Cast& operator=(const Cast&) = delete;

	arietta::CastDevice device() const {
		arietta::CastDevice d;
		d.address = "127.0.0.1";
		d.port = listener_.port();
		d.name = "Test Cast";
		d.model = "Stand-in";
		d.id = "fake-cast";
		return d;
	}
	Renderer& player() { return player_; }
	// What it was told to show with each thing it loaded.
	std::vector<arietta::Json> shown() const {
		std::lock_guard lock(mutex_);
		return shown_;
	}
	std::vector<std::string> orders() const {
		std::lock_guard lock(mutex_);
		return orders_;
	}
	std::vector<std::string> faults() const {
		std::lock_guard lock(mutex_);
		return faults_;
	}
	int pongs() const {
		std::lock_guard lock(mutex_);
		return pongs_;
	}
	int connections() const {
		std::lock_guard lock(mutex_);
		return connections_;
	}
	// Ends the connection that is open (the device restarted, the network went away for a moment).
	// `taken`: meanwhile another sender has started the same media player for itself, and plays.
	void drop(bool taken = false) {
		taken_ = taken;
		drop_ = true;
	}

private:
	using Clock = std::chrono::steady_clock;

	void note(const std::string& order) {
		std::lock_guard lock(mutex_);
		orders_.push_back(order);
	}
	void fault(const std::string& what) {
		std::lock_guard lock(mutex_);
		faults_.push_back(what);
	}

	void serve() {
		while (!stop_) {
			arietta::net::Stream connection = listener_.accept(100);
			if (!connection.valid()) continue;
			std::unique_ptr<arietta::TlsStream> tls = arietta::TlsStream::accept(std::move(connection), certificate_, key_, 3000);
			if (!tls) continue;
			{
				std::lock_guard lock(mutex_);
				++connections_;
			}
			talk(*tls);
		}
	}

	void send(arietta::TlsStream& tls, const std::string& from, const std::string& to, const std::string& space, const arietta::Json& what) {
		arietta::CastMessage m;
		m.source = from;
		m.destination = to;
		m.space = space;
		m.text = what.dump();
		const std::string frame = arietta::cast_frame(m);
		tls.write_all(frame.data(), frame.size(), 2000);
	}

	arietta::Json receiver_status(double id) {
		using arietta::Json;
		Json apps = Json::array();
		if (launched_ && Clock::now() >= up_at_ && !closed_)
			apps.push(Json::object()
			              .set("appId", Json::text("CC1AD845"))
			              .set("displayName", Json::text("Default Media Receiver"))
			              .set("sessionId", Json::text("session-" + app_))
			              .set("transportId", Json::text(web())));
		Json status = Json::object().set("applications", apps).set("volume", Json::object().set("level", Json::of(0.4)).set("muted", Json::yes_no(false)));
		return Json::object().set("requestId", Json::of(id)).set("type", Json::text("RECEIVER_STATUS")).set("status", status);
	}

	arietta::Json media_status(double id) {
		using arietta::Json;
		Json all = Json::array();
		if (media_ > 0) {
			const arietta::UpnpAnswer info = arietta::upnp_tell(transport_, kind_, "GetTransportInfo", {{"InstanceID", "0"}}, 2000);
			const arietta::UpnpAnswer place = arietta::upnp_tell(transport_, kind_, "GetPositionInfo", {{"InstanceID", "0"}}, 2000);
			const std::string state = info.value("CurrentTransportState");
			std::string cast = "IDLE";
			if (state == "PLAYING") cast = "PLAYING";
			else if (state == "PAUSED_PLAYBACK") cast = "PAUSED";
			else if (state == "TRANSITIONING") cast = "BUFFERING";
			Json one = Json::object().set("mediaSessionId", Json::of(media_)).set("playerState", Json::text(cast));
			const double t = arietta::upnp_seconds(place.value("RelTime"));
			if (t >= 0) one.set("currentTime", Json::of(t));
			if (cast == "IDLE") one.set("idleReason", Json::text("FINISHED"));
			one.set("media", Json::object().set("contentId", Json::text(content_)).set("streamType", Json::text("BUFFERED")));
			all.push(one);
		}
		return Json::object().set("requestId", Json::of(id)).set("type", Json::text("MEDIA_STATUS")).set("status", all);
	}

	void handle(arietta::TlsStream& tls, const arietta::CastMessage& m) {
		using arietta::Json;
		Json said;
		if (!arietta::parse_json(m.text, said)) return;
		const std::string type = said["type"].str();
		const double id = said["requestId"].num(0);
		if (m.space == "urn:x-cast:com.google.cast.tp.heartbeat") {
			if (type == "PING") send(tls, m.destination, m.source, m.space, Json::object().set("type", Json::text("PONG")));
			if (type == "PONG") {
				std::lock_guard lock(mutex_);
				++pongs_;
				pinged_ = false;
			}
			return;
		}
		if (m.space == "urn:x-cast:com.google.cast.tp.connection") {
			note(type + " " + m.destination);
			if (type == "CONNECT" && m.destination == web()) joined_ = true;
			return;
		}
		if (type == "SET_VOLUME") {
			note(type);
			fault("told to set its volume");
			return;
		}
		if (m.space == "urn:x-cast:com.google.cast.receiver") {
			note(type);
			if (type == "LAUNCH" && ways_.launches) {
				launched_ = true;
				closed_ = false;
				up_at_ = Clock::now() + std::chrono::milliseconds(ways_.launch_ms);
			}
			if (type == "LAUNCH" && !ways_.launches) {
				send(tls, "receiver-0", m.source, m.space, Json::object().set("requestId", Json::of(id)).set("type", Json::text("LAUNCH_ERROR")).set("reason", Json::text("NOT_FOUND")));
				return;
			}
			send(tls, "receiver-0", m.source, m.space, receiver_status(id));
			return;
		}
		if (m.space != "urn:x-cast:com.google.cast.media") return;
		if (m.destination != web() || !launched_ || closed_) {
			fault("a media order to " + m.destination + ", which runs no media player");
			return;
		}
		if (!joined_) {
			fault("a media order to " + m.destination + " by one who has not connected to it");
			return;
		}
		if (type == "GET_STATUS") {
			{
				std::lock_guard lock(mutex_);
				++questions_;
			}
			send(tls, web(), m.source, m.space, media_status(id));
			return;
		}
		if (type == "LOAD") {
			const std::string kind = said["media"]["contentType"].str();
			note("LOAD " + kind);
			if (!ways_.refuses.empty() && kind == ways_.refuses) {
				send(tls, web(), m.source, m.space, Json::object().set("requestId", Json::of(id)).set("type", Json::text("LOAD_FAILED")));
				return;
			}
			content_ = said["media"]["contentId"].str();
			const std::string title = said["media"]["metadata"]["title"].str();
			{
				std::lock_guard lock(mutex_);
				shown_.push_back(said["media"]["metadata"]);
			}
			arietta::UpnpAnswer a = arietta::upnp_tell(transport_, kind_, "SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", content_}, {"CurrentURIMetaData", arietta::upnp_item(content_, kind, title)}}, 3000);
			if (a.ok && said["autoplay"].boolean) a = arietta::upnp_tell(transport_, kind_, "Play", {{"InstanceID", "0"}, {"Speed", "1"}}, 3000);
			if (!a.ok) {
				send(tls, web(), m.source, m.space, Json::object().set("requestId", Json::of(id)).set("type", Json::text("LOAD_FAILED")));
				return;
			}
			media_ = ++sessions_;
			if (ways_.closes_after_load) close_at_ = Clock::now() + std::chrono::milliseconds(ways_.closes_after_ms);
			send(tls, web(), m.source, m.space, media_status(id));
			return;
		}
		if (type == "PLAY" || type == "PAUSE" || type == "STOP") {
			note(type);
			if ((long)said["mediaSessionId"].num(-1) != media_) {
				send(tls, web(), m.source, m.space, Json::object().set("requestId", Json::of(id)).set("type", Json::text("INVALID_REQUEST")).set("reason", Json::text("INVALID_MEDIA_SESSION_ID")));
				return;
			}
			arietta::upnp_tell(transport_, kind_, type == "PLAY" ? "Play" : type == "PAUSE" ? "Pause" : "Stop", {{"InstanceID", "0"}, {"Speed", "1"}}, 3000);
			Json answer = media_status(id);
			if (type == "STOP") {
				media_ = 0;
				answer = media_status(id);
			}
			send(tls, web(), m.source, m.space, answer);
			return;
		}
		note(type);
	}

	std::string web() const { return app_ == "1" ? "web-5" : "web-6"; }

	void talk(arietta::TlsStream& tls) {
		joined_ = false;
		std::string in;
		char buffer[16384];
		Clock::time_point pinged_at = Clock::now();
		while (!stop_ && !drop_) {
			const long got = tls.read(buffer, sizeof buffer, 20);
			if (got == 0 || (got < 0 && tls.broken())) break;
			if (got > 0) in.append(buffer, (size_t)got);
			while (in.size() >= 4) {
				const size_t n = (size_t)(unsigned char)in[0] << 24 | (size_t)(unsigned char)in[1] << 16 | (size_t)(unsigned char)in[2] << 8 | (unsigned char)in[3];
				if (in.size() < 4 + n) break;
				arietta::CastMessage m;
				if (arietta::read_cast_message(std::string_view(in).substr(4, n), m)) handle(tls, m);
				in.erase(0, 4 + n);
			}
			if (close_at_ != Clock::time_point{} && Clock::now() >= close_at_) {
				close_at_ = {};
				closed_ = true;
				media_ = 0;
				arietta::upnp_tell(transport_, kind_, "Stop", {{"InstanceID", "0"}}, 3000);
				send(tls, web(), "sender-arietta", "urn:x-cast:com.google.cast.tp.connection", arietta::Json::object().set("type", arietta::Json::text("CLOSE")));
			}
			if (Clock::now() - pinged_at > std::chrono::milliseconds(ways_.ping_ms)) {
				{
					std::lock_guard lock(mutex_);
					if (pinged_) faults_.push_back("a ping was not answered");
					pinged_ = true;
				}
				pinged_at = Clock::now();
				send(tls, "receiver-0", "sender-arietta", "urn:x-cast:com.google.cast.tp.heartbeat", arietta::Json::object().set("type", arietta::Json::text("PING")));
			}
		}
		if (drop_ && taken_) {
			app_ = "2";
			media_ = ++sessions_;
			content_ = "http://192.0.2.1/another-senders.mp3";
		}
		drop_ = false;
	}

	CastWays ways_;
	Renderer player_;
	std::string transport_, kind_;
	std::string certificate_, key_;
	arietta::net::Listener listener_;
	std::thread server_;
	std::atomic<bool> stop_{false}, drop_{false}, taken_{false};
	mutable std::mutex mutex_;
	std::vector<std::string> orders_, faults_;
	std::vector<arietta::Json> shown_;
	int pongs_ = 0, connections_ = 0, questions_ = 0;
	bool pinged_ = false;
	// Only the server's thread:
	bool launched_ = false, closed_ = false, joined_ = false;      // joined_: the sender has connected to the media player, on this connection
	std::string app_ = "1";                        // which start of the media player it is
	Clock::time_point up_at_{}, close_at_{};
	long media_ = 0, sessions_ = 0;
	std::string content_;
};

}  // namespace fake
