// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/endpoint_server.h"

#include <system_error>

#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <random>
#include <sstream>

#include "engine/ctdb.h"

namespace fs = std::filesystem;

namespace arietta::endpoint {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr int kHandshakeMs = 5000;
constexpr int kSendMs = 5000;
constexpr int kMostGreeting = 32;      // at once, and of one address:
constexpr int kMostGreetingFromOne = 4;
constexpr size_t kReadAhead = 256 << 10;       // samples read from the connection before they are played

}  // namespace

bool local_address(const std::string& address) {
	unsigned a, b, c, d;
	char rest;
	if (std::sscanf(address.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &rest) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return false;
	return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

// One sender's session: its control connection (read on a thread of its own), its audio
// connection and the output it plays to (both used by the worker alone).
class Server::Session {
public:
	Session(Server& server, net::Stream control, Key key, std::string sender, Id id, std::unique_ptr<Output> out, std::string out_why)
	    : server_(server), control_(std::move(control)), key_(key), sender_(std::move(sender)), id_(id), out_(std::move(out)),
	      out_why_(std::move(out_why)) {}
	~Session() { end({}); }

	const Id& id() const { return id_; }
	const Key& key() const { return key_; }
	const std::string& sender() const { return sender_; }
	bool over() const { return over_.load(); }

	// run() and end() are called with the server's taking_ held, or by the last who has it.
	void run() {
		controlling_ = std::thread([this] { control_loop(); });
		working_ = std::thread([this] { work_loop(); });
	}

	// Ends it (never from its own threads): with words for the sender, where there are any.
	void end(const std::string& words) {
		stop_ = true;
		abort_ = true;
		wake_.notify_all();
		if (controlling_.joinable()) controlling_.join();
		if (working_.joinable()) working_.join();
		if (!words.empty() && control_.valid()) {
			wire::Writer w;
			w.text(words);
			send(control_, Kind::Refused, w, 1000);
		}
		control_.finish(200);
		std::lock_guard lock(mutex_);
		if (audio_.valid()) audio_.finish(200);
	}

	// The sender's welcome, on the control connection, before run(): the session is known to the
	// server by then, since the sender's audio connection may come the moment it is read.
	bool welcome(const wire::Writer& w) { return send(control_, Kind::Welcome, w, kHandshakeMs); }

	bool attach_audio(net::Stream s) {
		std::lock_guard lock(mutex_);
		if (audio_.valid() || over_) return false;
		audio_ = std::move(s);
		wake_.notify_all();
		return true;
	}

private:
	struct Action {
		Kind kind;
		uint32_t n = 0;
		uint32_t stream = 0;                   // whose pause it is
		double gain = 1.0;                     // (with `n`, its number)
	};
	struct Item {
		explicit Item(Kind k) : kind(k) {}
		Kind kind;
		uint32_t generation = 0, n = 0;
		std::vector<uint8_t> bytes;
		size_t at = 0;
		AudioFormat format;
		Action volume{Kind::Gain};             // what a stream begins at
	};

	void finish_with(const std::string& why) {
		if (!over_.exchange(true)) server_.tell(why);
		stop_ = true;
		abort_ = true;
		wake_.notify_all();
	}

	void control_loop() {
		Inbox in(control_);
		int64_t heard = now_ms();
		while (!stop_) {
			Message m;
			const Inbox::Got got = in.next(m, 100);
			if (got == Inbox::Got::Gone) {
				finish_with("\"" + sender_ + "\" left.");
				break;
			}
			if (got == Inbox::Got::Nothing) {
				if (now_ms() - heard > server_.options_.quiet_ms) {
					finish_with("\"" + sender_ + "\" said nothing for a long time, and is taken to be gone.");
					break;
				}
				continue;
			}
			heard = now_ms();
			wire::Reader r(m.body);
			Action a{m.kind};
			switch (m.kind) {
			case Kind::Discard: a.n = r.u32(); break;
			case Kind::Pause:
				a.n = r.u8();
				a.stream = r.u32();
				break;
			case Kind::Gain: a = volume_from(r); break;
			case Kind::AskCaps: a.n = r.u32(); break;
			case Kind::Bye:
				finish_with("\"" + sender_ + "\" left.");
				return;
			default: continue;            // a ping, or what a later version says
			}
			if (r.bad()) continue;
			{
				std::lock_guard lock(mutex_);
				actions_.push_back(a);
			}
			abort_ = true;
			wake_.notify_all();
		}
	}

	static Action volume_from(wire::Reader& r) {
		Action a{Kind::Gain};
		a.gain = r.f64();
		a.n = r.u32();
		if (!(a.gain >= 0 && a.gain <= 16)) r.spoil();
		return a;
	}

	// The output's count of bytes, in bytes of what is sent: it may count what goes to the device (DSD over
	// PCM: a 32-bit word for each two bytes of DSD).
	uint64_t as_sent(uint64_t bytes) const { return counts_ == 1 ? bytes : (uint64_t)std::llround((double)bytes / counts_); }

	void say_status() {
		Status s;
		s.taken = taken_;
		s.stream = stream_;
		s.generation = generation_;
		s.received = received_;
		const bool open = out_ && out_->is_open();
		s.played = open ? as_sent(out_->played_bytes() - base_played_) : 0;
		s.finish = finish_taken_;
		s.finished = open && finish_taken_ > 0 && !audio_since_finish_ && pending_bytes_ == 0 && out_->finished();
		s.starved = open ? out_->starved_seconds() : 0;
		if (open && out_->failed()) {
			s.failed = true;
			s.can_retry = out_->can_retry();
			s.error = out_->last_error();
			s.moved = out_->moved();
		}
		wire::Writer w;
		put(w, s);
		if (!send(control_, Kind::Status, w, kSendMs)) finish_with("\"" + sender_ + "\" could not be reached any more.");
		said_at_ = now_ms();
	}

	void say_path(bool always) {
		if (!out_ || !out_->is_open()) return;
		const OutputPath p = out_->path();
		const std::string mark = p.text + '\n' + p.device + (p.exact ? "1" : "0") + (p.resampled ? "1" : "0") + std::to_string(p.system_rate) + '/' +
		                         std::to_string(p.device_bits) + (p.unchanged ? "1" : "0") + (p.verified ? "1" : "0") + (p.shaped ? "1" : "0");
		if (!always && mark == path_said_) return;
		path_said_ = mark;
		wire::Writer w;
		w.u32(stream_);
		put(w, p);
		send(control_, Kind::Path, w, kSendMs);
	}

	void discard_to(uint32_t generation) {
		if (generation <= generation_) return;
		generation_ = generation;
		std::erase_if(items_, [&](const Item& i) {
			const bool old = (i.kind == Kind::Samples || i.kind == Kind::Finish || i.kind == Kind::Softly) && i.generation < generation;
			if (old && i.kind == Kind::Samples) pending_bytes_ -= i.bytes.size() - i.at;
			return old;
		});
		received_ = 0;
		// An output given nothing since it was opened has nothing to drop: the first audio of
		// every stream comes with a generation of its own (the sender counts one at each open),
		// and the output was cut there for nothing.
		if (out_ && out_->is_open() && out_->written_bytes() > 0) {
			out_->discard();
			base_played_ = out_->played_bytes();
		}
		audio_since_finish_ = false;
		said_at_ = 0;                          // said at once
	}

	void apply(const Action& a) {
		switch (a.kind) {
		case Kind::Discard: discard_to(a.n); break;
		case Kind::Pause:
			// (It may come after the stream it was asked of was closed and the next one opened.)
			if (out_ && out_->is_open() && a.stream == stream_) out_->set_paused(a.n != 0);
			break;
		case Kind::Gain:
			// (It may come after the stream that was opened with a newer one.)
			if (a.n <= volume_n_) break;
			volume_n_ = a.n;
			if (out_) out_->set_gain(a.gain);
			break;
		case Kind::AskCaps: {
			wire::Writer w;
			w.u32(a.n);
			put(w, out_ ? out_->capabilities() : DeviceCaps{});
			send(control_, Kind::Caps, w, kSendMs);
			break;
		}
		default: break;
		}
	}

	// A message of the audio connection: false if it is the end of the session.
	bool take_audio(const Message& m) {
		++taken_;
		wire::Reader r(m.body);
		Item item{m.kind};
		switch (m.kind) {
		case Kind::Open:
			item.n = r.u32();
			if (!take(r, item.format)) {
				finish_with("\"" + sender_ + "\" sent a format this endpoint does not know.");
				return false;
			}
			item.volume = volume_from(r);
			break;
		case Kind::Close: item.n = r.u32(); break;
		case Kind::Finish:
			item.generation = r.u32();
			item.n = r.u32();
			break;
		case Kind::Softly: item.generation = r.u32(); break;
		case Kind::Samples: {
			item.generation = r.u32();
			const uint32_t crc = r.u32();
			size_t n = 0;
			const uint8_t* data = r.rest(n);
			if (r.bad()) break;
			if (crc32_of(data, n) != crc) {
				finish_with("The audio from \"" + sender_ + "\" arrived damaged (its check did not agree), and is not played.");
				return false;
			}
			if (item.generation < generation_) return true;      // before a jump: dropped
			// After a jump whose order has not come yet on the other connection (it comes, and
			// is then nothing new).
			if (item.generation > generation_) discard_to(item.generation);
			received_ += n;
			item.bytes.assign(data, data + n);
			pending_bytes_ += n;
			break;
		}
		default: return true;
		}
		if (r.bad()) {
			finish_with("\"" + sender_ + "\" sent what this endpoint does not understand.");
			return false;
		}
		if (m.kind == Kind::Finish || m.kind == Kind::Softly) {
			if (item.generation < generation_) return true;
			// So that the jump, when its order comes, does not undo what this asks (a fade-in).
			if (item.generation > generation_) discard_to(item.generation);
		}
		items_.push_back(std::move(item));
		return true;
	}

	// Does what the first item asks, as far as it can now: false if it has to wait.
	bool step() {
		if (items_.empty()) return false;
		Item& i = items_.front();
		switch (i.kind) {
		case Kind::Open: {
			if (out_ && out_->is_open()) out_->close();
			stream_ = i.n;
			received_ = 0;
			finish_taken_ = 0;
			audio_since_finish_ = false;
			// Nothing is heard at another volume than the one that was set when it was asked for, or since.
			apply(i.volume);
			// (That it was asked for has come: the device may take long to open.)
			say_status();
			std::string error = out_why_;
			bool ok = false;
			if (out_) ok = out_->open(i.format, &error);
			base_played_ = 0;
			const double sent = i.format.frame_rate() * (double)i.format.frame_bytes(), counted = ok ? out_->bytes_per_second() : 0;
			counts_ = sent > 0 && counted > 0 ? counted / sent : 1;
			path_said_.clear();
			// The path first: the sender's open() returns at "Opened", and what plays there is
			// planned from the path at once (as with every output, open returns with it settled).
			if (ok) say_path(true);
			wire::Writer w;
			w.u32(stream_);
			w.u8(ok ? 1 : 0);
			w.text(ok ? std::string() : error);
			w.u8(out_ && !ok && out_->can_retry() ? 1 : 0);
			w.text(out_ && !ok ? out_->moved() : std::string());
			send(control_, Kind::Opened, w, kSendMs);
			server_.tell(ok ? "\"" + sender_ + "\" plays " + i.format.describe() + "." : "\"" + sender_ + "\" asked for " + i.format.describe() + ": " + error);
			break;
		}
		case Kind::Close:
			if (out_ && out_->is_open() && stream_ == i.n) out_->close();
			break;
		case Kind::Finish:
			if (out_ && out_->is_open()) out_->finish();
			finish_taken_ = i.n;
			audio_since_finish_ = false;
			break;
		case Kind::Softly:
			if (out_ && out_->is_open()) out_->begin_softly();
			break;
		case Kind::Samples: {
			if (!out_ || !out_->is_open() || out_->failed()) {
				pending_bytes_ -= i.bytes.size() - i.at;
				break;                         // nowhere to play it: thrown away
			}
			const size_t frame = std::max<size_t>(1, out_->format().frame_bytes());
			size_t n = i.bytes.size() - i.at;
			if (const double bps = out_->bytes_per_second(); bps > 0) {
				const double queued = (double)(out_->written_bytes() - out_->played_bytes());
				const double room = server_.options_.lead_seconds * bps - queued;
				if (room < (double)frame) return false;
				n = std::min(n, (size_t)as_sent((uint64_t)room));
			}
			if (n >= frame) n -= n % frame;
			abort_ = false;
			const uint64_t before = out_->written_bytes();
			const bool ok = out_->write(i.bytes.data() + i.at, n, abort_);
			const size_t done = ok ? n : (size_t)std::min<uint64_t>(n, as_sent(out_->written_bytes() - before));
			i.at += done;
			pending_bytes_ -= done;
			audio_since_finish_ = true;
			if (i.at < i.bytes.size()) return done > 0;
			break;
		}
		default: break;
		}
		items_.pop_front();
		return true;
	}

	void work_loop() {
		std::unique_ptr<Inbox> in;
		while (!stop_) {
			std::vector<Action> actions;
			{
				std::unique_lock lock(mutex_);
				if (!audio_.valid() && actions_.empty()) wake_.wait_for(lock, std::chrono::milliseconds(50));
				actions.swap(actions_);
				if (!in && audio_.valid()) in = std::make_unique<Inbox>(audio_);
			}
			for (const Action& a : actions) apply(a);
			if (stop_) break;
			bool moved = false;
			while (step()) moved = true;
			if (in && pending_bytes_ < kReadAhead) {
				Message m;
				const Inbox::Got got = in->next(m, moved || !items_.empty() ? 0 : 20);
				if (got == Inbox::Got::Gone) {
					finish_with("\"" + sender_ + "\" left.");
					break;
				}
				if (got == Inbox::Got::Message && !take_audio(m)) break;
				if (got == Inbox::Got::Message) moved = true;
			}
			if (!moved && !items_.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
			const bool open = out_ && out_->is_open();
			if (now_ms() - said_at_ >= (open ? 50 : 1000)) {
				say_status();
				if (open && now_ms() - path_at_ >= 250) {
					say_path(false);
					path_at_ = now_ms();
				}
			}
		}
		if (out_ && out_->is_open()) out_->close();
		out_.reset();
	}

	Server& server_;
	net::Stream control_;
	Key key_;
	std::string sender_;
	Id id_;
	std::unique_ptr<Output> out_;
	std::string out_why_;
	std::thread controlling_, working_;
	std::atomic<bool> stop_{false}, abort_{false}, over_{false};
	std::mutex mutex_;
	std::condition_variable wake_;
	std::vector<Action> actions_;              // under mutex_
	net::Stream audio_;                        // set under mutex_, then the worker's
	// The worker's:
	std::deque<Item> items_;
	size_t pending_bytes_ = 0;
	uint32_t stream_ = 0, generation_ = 0, finish_taken_ = 0;
	uint64_t received_ = 0, base_played_ = 0;
	double counts_ = 1;                        // of the output's bytes, how many to one that is sent
	bool audio_since_finish_ = false;
	uint32_t volume_n_ = 0;                    // the number of the volume its output has (0: none yet)
	uint32_t taken_ = 0;                       // messages of the audio connection, in this session
	int64_t said_at_ = 0, path_at_ = 0;
	std::string path_said_;
};

Server::Server(Options options) : options_(std::move(options)) {}

Server::~Server() { stop(); }

void Server::tell(const std::string& words) const {
	if (options_.say) options_.say(words);
}

bool Server::load_keys(std::string* error) {
	std::string text;
	if (!read_keys_file(options_.keys_file, text)) {
		if (error) *error = "its keys are in " + options_.keys_file + ", which cannot be read";
		return false;
	}
	std::istringstream in(text);
	bool have_id = false;
	std::string line;
	while (std::getline(in, line)) {
		std::istringstream words(line);
		std::string what, a, b;
		words >> what >> a;
		if (what == "endpoint" && id_from_text(a, id_)) have_id = true;
		if (what == "sender") {
			words >> b;
			std::string name;
			std::getline(words, name);
			if (!name.empty() && name[0] == ' ') name.erase(0, 1);
			Id sender;
			Known known;
			if (id_from_text(a, sender) && key_from_text(b, known.key)) {
				known.name = name;
				keys_[sender] = known;
			}
		}
	}
	if (have_id) return true;
	id_ = random_id();
	if (!save_keys()) {
		if (error) *error = "its keys cannot be kept in " + options_.keys_file;
		return false;
	}
	return true;
}

bool Server::save_keys() {
	std::string text = "endpoint " + id_text(id_) + '\n';
	for (const auto& [sender, known] : keys_) text += "sender " + id_text(sender) + ' ' + hex(known.key.data(), known.key.size()) + ' ' + known.name + '\n';
	return write_keys_file(options_.keys_file, text);
}

void Server::new_figures() {
	std::random_device random;
	char text[8];
	std::snprintf(text, sizeof text, "%06u", (unsigned)(random() % 1000000));
	figures_ = text;
	wrong_ = 0;
	shut_until_ms_ = 0;
}

std::string Server::figures() const {
	std::lock_guard lock(mutex_);
	return figures_;
}

bool Server::busy() const {
	std::lock_guard lock(mutex_);
	return session_ && !session_->over();
}

bool Server::start(std::string* error) {
	if (!load_keys(error)) return false;
	if (!listener_.listen(options_.port, error, options_.only_here)) return false;
	{
		std::lock_guard lock(mutex_);
		new_figures();
	}
	tell("Waiting for Arietta at port " + std::to_string(listener_.port()) + ". To pair it, type these figures in Arietta: " + figures());
	accepting_ = std::thread([this] { accept_loop(); });
	return true;
}

void Server::stop() {
	if (stopping_.exchange(true)) return;
	if (accepting_.joinable()) accepting_.join();
	std::vector<Greeter> greeters;
	std::shared_ptr<Session> session;
	{
		std::lock_guard lock(mutex_);
		greeters.swap(greeters_);
		session.swap(session_);
	}
	for (Greeter& g : greeters)
		if (g.thread.joinable()) g.thread.join();
	// No words: as one that is switched off, so that the sender tries it again when it is back.
	if (session) session->end({});
	listener_.close();
}

void Server::accept_loop() {
	while (!stopping_) {
		net::Stream s = listener_.accept(200);
		{
			// A session that ended by itself is let go of (later, while somebody is taking the endpoint).
			std::shared_ptr<Session> ended;
			const std::unique_lock taking(taking_, std::try_to_lock);
			if (taking) {
				std::lock_guard lock(mutex_);
				if (session_ && session_->over()) ended.swap(session_);
			}
			if (ended) ended->end({});
		}
		// The handshakes that are over are let go of (endpoint_server.h).
		{
			std::vector<Greeter> over;
			{
				std::lock_guard lock(mutex_);
				for (size_t i = 0; i < greeters_.size();) {
					if (!greeters_[i].over->load()) { ++i; continue; }
					over.push_back(std::move(greeters_[i]));
					greeters_.erase(greeters_.begin() + (ptrdiff_t)i);
				}
			}
			for (Greeter& g : over)
				if (g.thread.joinable()) g.thread.join();
		}
		if (!s.valid()) continue;
		const std::string from = s.peer_address();
		if (greeting_ >= kMostGreeting || !local_address(from)) continue;   // closed as it goes
		{
			// One computer with connections that say nothing keeps nobody else away.
			std::lock_guard lock(mutex_);
			if (std::count_if(greeters_.begin(), greeters_.end(), [&](const Greeter& g) { return g.from == from && !g.over->load(); }) >= kMostGreetingFromOne) continue;
		}
		++greeting_;
		Greeter g;
		g.from = from;
		// (A thread the system will not give is a connection turned away, not the endpoint's end.)
		try {
			g.thread = std::thread([this, over = g.over, s = std::move(s)]() mutable {
				greet(std::move(s));
				--greeting_;
				over->store(true);
			});
		} catch (const std::system_error&) {
			--greeting_;
			continue;
		}
		std::lock_guard lock(mutex_);
		greeters_.push_back(std::move(g));
	}
}

size_t Server::greeters_kept() const {
	std::lock_guard lock(mutex_);
	return greeters_.size();
}

void Server::greet(net::Stream s) {
	const std::string peer = s.peer_address();
	const Nonce nonce = random_nonce();
	{
		wire::Writer w;
		w.u16(kVersion);
		w.bytes(id_.data(), id_.size());
		w.text(options_.name);
		w.bytes(nonce.data(), nonce.size());
		if (!send(s, Kind::Challenge, w, kHandshakeMs)) return;
	}
	const auto refuse = [&](const std::string& words) {
		wire::Writer w;
		w.text(words);
		send(s, Kind::Refused, w, 1000);
		s.finish(200);
	};
	Inbox in(s);
	Message m;
	if (in.next(m, kHandshakeMs) != Inbox::Got::Message) return;
	wire::Reader r(m.body);
	const uint16_t version = r.u16();
	if (r.bad()) return;
	if (version != kVersion) {
		refuse(version < kVersion ? "This endpoint is of a newer release of Arietta than the one that plays to it: put the newer one there too."
		                          : "This endpoint is of an older release of Arietta than the one that plays to it: put the newer one here too.");
		return;
	}
	Id sender{};
	Nonce theirs{};
	std::string name;
	Key key{};
	if (m.kind == Kind::Audio) {
		Id session_id{};
		Digest shown{};
		r.bytes(session_id.data(), session_id.size());
		r.bytes(theirs.data(), theirs.size());
		r.bytes(shown.data(), shown.size());
		if (r.bad()) return;
		std::shared_ptr<Session> session;
		{
			std::lock_guard lock(mutex_);
			session = session_;
		}
		if (!session || session->over() || session->id() != session_id || !same_digest(shown, proof(session->key(), "audio", nonce, &session_id))) {
			refuse("This endpoint has no such session.");
			return;
		}
		wire::Writer w;
		const Digest mine = proof(session->key(), "endpoint", theirs);
		w.bytes(mine.data(), mine.size());
		w.bytes(session_id.data(), session_id.size());
		put(w, DeviceCaps{});
		if (send(s, Kind::Welcome, w, kHandshakeMs)) session->attach_audio(std::move(s));
		return;
	}
	if (m.kind == Kind::Pair) {
		r.bytes(sender.data(), sender.size());
		name = r.text(256);
		const std::string typed = r.text(64);
		r.bytes(theirs.data(), theirs.size());
		if (r.bad()) return;
		std::unique_lock lock(mutex_);
		if (shut_until_ms_ < 0 || now_ms() < shut_until_ms_) {
			lock.unlock();
			refuse(shut_until_ms_ < 0 ? "Pairing with this endpoint is shut after too many wrong figures: start the endpoint again for new ones."
			                          : "Pairing with this endpoint is shut for a minute after five wrong figures.");
			return;
		}
		if (typed != figures_) {
			++wrong_;
			if (wrong_ >= 10) shut_until_ms_ = -1;
			else if (wrong_ % 5 == 0) shut_until_ms_ = now_ms() + 60000;
			lock.unlock();
			tell("Wrong figures typed at " + peer + ".");
			refuse("Those are not the figures this endpoint shows.");
			return;
		}
		key = random_key();
		keys_[sender] = Known{key, name};
		const bool kept = save_keys();
		new_figures();
		const std::string next = figures_;
		lock.unlock();
		if (!kept) tell("The key for \"" + name + "\" could not be kept in " + options_.keys_file + ": it is known until the endpoint stops.");
		tell("\"" + name + "\" at " + peer + " was paired. The figures for the next one: " + next);
		wire::Writer w;
		w.bytes(key.data(), key.size());
		if (!send(s, Kind::Key, w, kHandshakeMs)) return;
	} else if (m.kind == Kind::Control) {
		Digest shown{};
		r.bytes(sender.data(), sender.size());
		r.bytes(theirs.data(), theirs.size());
		r.bytes(shown.data(), shown.size());
		if (r.bad()) return;
		bool known = false;
		{
			std::lock_guard lock(mutex_);
			if (const auto at = keys_.find(sender); at != keys_.end()) {
				key = at->second.key;
				name = at->second.name;
				known = same_digest(shown, proof(key, "control", nonce));
			}
		}
		if (!known) {
			refuse(kUnknownSender);
			return;
		}
	} else {
		return;
	}
	// A sender proven: it takes the endpoint (another one is told so, and lets go of the output first).
	// One at a time, from here until its session has begun: the next to come ends a session that runs.
	std::lock_guard taking(taking_);
	std::shared_ptr<Session> old;
	{
		std::lock_guard lock(mutex_);
		old.swap(session_);
	}
	if (old) old->end(old->over() ? std::string() : "Another Arietta, \"" + name + "\", plays to this endpoint now.");
	std::string why;
	std::unique_ptr<Output> out = options_.make_output ? options_.make_output(&why) : nullptr;
	if (!out && why.empty()) why = "this endpoint has no output to play to";
	const Id session_id = random_id();
	const DeviceCaps caps = out ? out->capabilities() : DeviceCaps{};
	// Known before the sender is welcomed: its audio connection may come the moment it reads the
	// welcome, and found nothing ("no such session") where the session was set after it (seen on
	// a busy machine, 2026-12-13).
	auto session = std::make_shared<Session>(*this, std::move(s), key, name, session_id, std::move(out), why);
	{
		std::lock_guard lock(mutex_);
		if (stopping_) return;
		session_ = session;
	}
	wire::Writer w;
	const Digest mine = proof(key, "endpoint", theirs);
	w.bytes(mine.data(), mine.size());
	w.bytes(session_id.data(), session_id.size());
	put(w, caps);
	if (!session->welcome(w)) {
		std::lock_guard lock(mutex_);
		if (session_ == session) session_.reset();
		return;   // and the session ends as it goes
	}
	if (options_.pause_after_welcome_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(options_.pause_after_welcome_ms));
	session->run();
	tell("\"" + name + "\" came from " + peer + ".");
}

}  // namespace arietta::endpoint
