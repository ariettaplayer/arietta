// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/endpoint_output.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "engine/ctdb.h"

namespace fs = std::filesystem;

namespace arietta {

using namespace endpoint;

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr int kOpenMs = 20000;                 // an endpoint's output may take long to open (a card asked of its holder)
constexpr int kQuietMs = 6000;                 // an endpoint that says nothing for so long is gone
constexpr int kPingMs = 2000;

// The keys file: this Arietta's id ("self ID"), and a line for each endpoint paired with
// ("endpoint ID KEY NAME"). Written for its owner alone.
struct Keys {
	Id self{};
	bool have_self = false;
	struct Paired {
		Key key{};
		std::string name;
	};
	std::map<Id, Paired> endpoints;
};

Keys read_keys(const std::string& file) {
	Keys k;
	std::ifstream in(file);
	std::string line;
	while (std::getline(in, line)) {
		std::istringstream words(line);
		std::string what, a, b;
		words >> what >> a;
		if (what == "self" && id_from_text(a, k.self)) k.have_self = true;
		if (what == "endpoint") {
			words >> b;
			std::string name;
			std::getline(words, name);
			if (!name.empty() && name[0] == ' ') name.erase(0, 1);
			Id id;
			Keys::Paired p;
			if (id_from_text(a, id) && key_from_text(b, p.key)) {
				p.name = name;
				k.endpoints[id] = p;
			}
		}
	}
	return k;
}

bool write_keys(const std::string& file, const Keys& k) {
	std::error_code ec;
	const fs::path path(file);
	if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
	const fs::path writing = path.string() + ".writing";
	{
		std::ofstream out(writing, std::ios::trunc);
		if (!out) return false;
		fs::permissions(writing, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
		out << "self " << id_text(k.self) << '\n';
		for (const auto& [id, p] : k.endpoints) out << "endpoint " << id_text(id) << ' ' << hex(p.key.data(), p.key.size()) << ' ' << p.name << '\n';
		out.flush();
		if (!out) return false;
	}
	fs::rename(writing, path, ec);
	return !ec;
}

// Reads the endpoint's challenge: its version, id, name and value.
bool read_challenge(Inbox& in, Id& id, std::string& name, Nonce& nonce, int timeout_ms, std::string* error) {
	Message m;
	if (in.next(m, timeout_ms) != Inbox::Got::Message || m.kind != Kind::Challenge) {
		if (error) *error = "it does not answer as an endpoint of Arietta does";
		return false;
	}
	wire::Reader r(m.body);
	const uint16_t version = r.u16();
	r.bytes(id.data(), id.size());
	name = r.text(256);
	r.bytes(nonce.data(), nonce.size());
	if (r.bad()) {
		if (error) *error = "it does not answer as an endpoint of Arietta does";
		return false;
	}
	if (version != kVersion) {
		if (error) *error = "it speaks version " + std::to_string(version) + " of Arietta's protocol, and this Arietta version " + std::to_string(kVersion) +
		                    ": the two must be of releases that speak the same";
		return false;
	}
	return true;
}

// Reads the endpoint's welcome, which must prove the key: the session and its abilities.
bool read_welcome(Inbox& in, const Key& key, const Nonce& mine, Id& session, DeviceCaps& caps, int timeout_ms, std::string* error) {
	Message m;
	if (in.next(m, timeout_ms) != Inbox::Got::Message) {
		if (error) *error = "it did not answer";
		return false;
	}
	if (m.kind == Kind::Refused) {
		wire::Reader r(m.body);
		const std::string words = r.text(4096);
		if (error) *error = words.empty() ? "it refused" : words;
		return false;
	}
	wire::Reader r(m.body);
	Digest shown{};
	r.bytes(shown.data(), shown.size());
	r.bytes(session.data(), session.size());
	if (m.kind != Kind::Welcome || !take(r, caps) || !same_digest(shown, proof(key, "endpoint", mine))) {
		if (error) *error = "it could not prove that it is the endpoint this Arietta was paired with";
		return false;
	}
	return true;
}

}  // namespace

EndpointOutput::EndpointOutput(Options options) : options_(std::move(options)) {}

EndpointOutput::~EndpointOutput() {
	if (connected_) {
		wire::Writer w;
		tell(Kind::Bye, w);
	}
	drop_connection();
}

std::string EndpointOutput::named() const {
	std::lock_guard lock(mutex_);
	return named_held();
}

std::string EndpointOutput::named_held() const {
	return endpoint_name_.empty() ? "the endpoint at " + options_.host : "the endpoint \"" + endpoint_name_ + "\"";
}

std::string EndpointOutput::endpoint_name() const {
	std::lock_guard lock(mutex_);
	return endpoint_name_;
}

bool EndpointOutput::tell(Kind kind, const wire::Writer& w) const {
	std::lock_guard lock(sending_);
	return control_.valid() && send(const_cast<net::Stream&>(control_), kind, w, options_.answer_ms);
}

void EndpointOutput::drop_connection() {
	std::lock_guard lock(connecting_);
	quit_ = true;
	changed_.notify_all();
	if (reading_.joinable()) reading_.join();
	if (sending_thread_.joinable()) sending_thread_.join();
	{
		std::lock_guard send_lock(sending_);
		control_.close();
	}
	audio_.close();
	connected_ = false;
	quit_ = false;
}

void EndpointOutput::lose(const std::string& words, bool retry) {
	std::lock_guard lock(mutex_);
	if (!failed_) {
		failed_ = true;
		retry_ = retry;
		error_ = words;
	}
	connected_ = false;
	changed_.notify_all();
}

bool EndpointOutput::reach(std::string* error) { return connect(error); }

bool EndpointOutput::connect(std::string* error) {
	if (connected_) return true;
	drop_connection();                         // what is left of a connection that broke
	std::lock_guard lock(connecting_);
	const auto fail = [&](const std::string& why) {
		if (error) *error = (endpoint_name_.empty() ? "the endpoint at " + options_.host : "the endpoint \"" + endpoint_name_ + "\"") + ": " + why;
		control_.close();
		audio_.close();
		return false;
	};
	Keys keys = read_keys(options_.keys_file);
	if (!keys.have_self) {
		keys.self = random_id();
		keys.have_self = true;
		if (!write_keys(options_.keys_file, keys)) return fail("this Arietta's keys cannot be kept in " + options_.keys_file);
	}
	own_ = keys.self;
	std::string why;
	control_ = net::connect_to(options_.host, options_.port, options_.answer_ms, &why);
	if (!control_.valid()) return fail("it cannot be reached (" + why + ")");
	Inbox in(control_);
	Id id{};
	Nonce theirs{};
	std::string name;
	if (!read_challenge(in, id, name, theirs, options_.answer_ms, &why)) return fail(why);
	{
		std::lock_guard state(mutex_);
		endpoint_name_ = name;
	}
	const Nonce mine = random_nonce();
	Key key{};
	if (const auto at = keys.endpoints.find(id); at != keys.endpoints.end()) {
		key = at->second.key;
		wire::Writer w;
		w.u16(kVersion);
		w.bytes(own_.data(), own_.size());
		w.bytes(mine.data(), mine.size());
		const Digest p = proof(key, "control", theirs);
		w.bytes(p.data(), p.size());
		if (!send(control_, Kind::Control, w, options_.answer_ms)) return fail("it stopped answering");
	} else {
		if (options_.figures.empty()) return fail("it has not been paired with this Arietta yet: type the six figures it shows");
		// Seen through, whoever gives up waiting for the output (net::GiveUp): the endpoint keeps the
		// key it makes and shows other figures from then on, so its answer must not be missed.
		static const std::atomic<bool> never{false};
		const net::GiveUp seen_through(never);
		wire::Writer w;
		w.u16(kVersion);
		w.bytes(own_.data(), own_.size());
		w.text(options_.name);
		w.text(options_.figures);
		w.bytes(mine.data(), mine.size());
		if (!send(control_, Kind::Pair, w, options_.answer_ms)) return fail("it stopped answering");
		Message m;
		if (in.next(m, options_.answer_ms) != Inbox::Got::Message) return fail("it did not answer");
		wire::Reader r(m.body);
		if (m.kind == Kind::Refused) return fail(r.text(4096));
		r.bytes(key.data(), key.size());
		if (m.kind != Kind::Key || r.bad()) return fail("it does not answer as an endpoint of Arietta does");
		keys.endpoints[id] = Keys::Paired{key, name};
		if (!write_keys(options_.keys_file, keys)) return fail("its key cannot be kept in " + options_.keys_file);
	}
	Id session{};
	DeviceCaps caps;
	if (!read_welcome(in, key, mine, session, caps, options_.answer_ms, &why)) return fail(why);
	// The volume, before anything can be opened in this session: the endpoint made a new output
	// for it, which is at full volume.
	{
		std::lock_guard lock(sending_);
		wire::Writer w;
		w.f64(gain_);
		if (!send(control_, Kind::Gain, w, options_.answer_ms)) return fail("it stopped answering");
	}
	// The audio connection, for the same session.
	audio_ = net::connect_to(options_.host, options_.port, options_.answer_ms, &why);
	if (!audio_.valid()) return fail("it cannot be reached (" + why + ")");
	Inbox audio_in(audio_);
	Id id2{};
	Nonce theirs2{};
	if (!read_challenge(audio_in, id2, name, theirs2, options_.answer_ms, &why)) return fail(why);
	if (id2 != id) return fail("another endpoint answered at its address");
	const Nonce mine2 = random_nonce();
	{
		wire::Writer w;
		w.u16(kVersion);
		w.bytes(session.data(), session.size());
		w.bytes(mine2.data(), mine2.size());
		const Digest p = proof(key, "audio", theirs2, &session);
		w.bytes(p.data(), p.size());
		if (!send(audio_, Kind::Audio, w, options_.answer_ms)) return fail("it stopped answering");
	}
	Id session2{};
	DeviceCaps none;
	if (!read_welcome(audio_in, key, mine2, session2, none, options_.answer_ms, &why)) return fail(why);
	{
		std::lock_guard state(mutex_);
		endpoint_id_ = id;
		key_ = key;
		session_ = session;
		caps_ = caps;
		caps_at_ms_ = now_ms();
		failed_ = false;
		retry_ = false;
		error_.clear();
		status_ = {};
		items_.clear();
		queued_bytes_ = 0;
	}
	connected_ = true;
	reading_ = std::thread([this] { read_loop(); });
	sending_thread_ = std::thread([this] { send_loop(); });
	return true;
}

void EndpointOutput::read_loop() {
	Inbox in(control_);
	int64_t heard = now_ms(), pinged = now_ms();
	while (!quit_) {
		if (now_ms() - pinged >= kPingMs) {
			wire::Writer w;
			tell(Kind::Ping, w);
			pinged = now_ms();
		}
		Message m;
		const Inbox::Got got = in.next(m, 100);
		if (got == Inbox::Got::Gone) {
			lose(named() + " stopped answering (was it switched off, or the network lost?)", true);
			return;
		}
		if (got == Inbox::Got::Nothing) {
			if (now_ms() - heard > kQuietMs) {
				lose(named() + " stopped answering (was it switched off, or the network lost?)", true);
				return;
			}
			continue;
		}
		heard = now_ms();
		wire::Reader r(m.body);
		std::lock_guard lock(mutex_);
		switch (m.kind) {
		case Kind::Opened: {
			const uint32_t stream = r.u32();
			const bool ok = r.u8() != 0;
			std::string words = r.text(4096);
			const bool retry = r.u8() != 0;
			std::string moved = r.text(4096);
			if (r.bad() || stream != stream_) break;
			opened_said_ = true;
			opened_ok_ = ok;
			opened_words_ = std::move(words);
			opened_retry_ = retry;
			opened_moved_ = std::move(moved);
			break;
		}
		case Kind::Status: {
			Status s;
			if (take(r, s) && s.stream == stream_) status_ = std::move(s);
			break;
		}
		case Kind::Path: {
			const uint32_t stream = r.u32();
			OutputPath p;
			if (take(r, p) && stream == stream_) path_ = std::move(p);
			break;
		}
		case Kind::Caps: {
			DeviceCaps c;
			if (take(r, c)) {
				caps_ = std::move(c);
				caps_at_ms_ = now_ms();
				++caps_seq_;
			}
			break;
		}
		case Kind::Refused: {
			const std::string words = r.text(4096);
			failed_ = true;
			retry_ = false;
			error_ = named_held() + ": " + (words.empty() ? std::string("it let go of this Arietta") : words);
			connected_ = false;
			changed_.notify_all();
			return;
		}
		default: break;
		}
		changed_.notify_all();
	}
}

void EndpointOutput::send_loop() {
	while (!quit_) {
		Kind kind{};
		wire::Writer w;
		{
			std::unique_lock lock(mutex_);
			if (items_.empty() || !connected_) {
				changed_.wait_for(lock, std::chrono::milliseconds(50));
				continue;
			}
			Item& i = items_.front();
			kind = i.kind;
			if (i.kind == Kind::Samples) {
				// Never more in flight than the endpoint is about to play.
				const double bps = format_.frame_rate() * (double)format_.frame_bytes();
				const uint64_t taken = status_.generation == generation_ ? status_.received : 0;
				const uint64_t in_flight = sent_ > taken ? sent_ - taken : 0;
				const double allowed = options_.in_flight_seconds * bps - (double)in_flight;
				const size_t frame = std::max<size_t>(1, format_.frame_bytes());
				size_t n = std::min(i.bytes.size() - i.at, kPiece);
				if (bps > 0) n = std::min(n, allowed > 0 ? (size_t)allowed : 0);
				if (n >= frame) n -= n % frame;
				else if (i.bytes.size() - i.at >= frame) n = 0;
				if (n == 0) {
					changed_.wait_for(lock, std::chrono::milliseconds(20));
					continue;
				}
				w.u32(i.generation);
				w.u32(crc32_of(i.bytes.data() + i.at, n));
				w.bytes(i.bytes.data() + i.at, n);
				i.at += n;
				queued_bytes_ -= n;
				if (i.generation == generation_) sent_ += n;
				if (i.at == i.bytes.size()) items_.pop_front();
				changed_.notify_all();
			} else {
				switch (i.kind) {
				case Kind::Open:
					w.u32(i.n);
					put(w, i.format);
					break;
				case Kind::Close: w.u32(i.n); break;
				case Kind::Finish:
					w.u32(i.generation);
					w.u32(i.n);
					break;
				case Kind::Softly: w.u32(i.generation); break;
				default: break;
				}
				items_.pop_front();
			}
		}
		if (!send(audio_, kind, w, options_.answer_ms * 2)) {
			lose(named() + " stopped taking the audio (was it switched off, or the network lost?)", true);
			return;
		}
	}
}

bool EndpointOutput::open(const AudioFormat& fmt, std::string* error) {
	if (open_) close();
	std::string why;
	if (!connect(&why)) {
		if (error) *error = why;
		return false;
	}
	uint32_t stream;
	{
		std::lock_guard lock(mutex_);
		format_ = fmt;
		stream = ++stream_;
		++generation_;
		written_ = base_ = sent_ = 0;
		finish_n_ = 0;
		written_since_finish_ = false;
		status_ = {};
		path_ = {};
		opened_said_ = false;
		failed_ = false;
		retry_ = false;
		error_.clear();
		Item item{Kind::Open};
		item.n = stream;
		item.format = fmt;
		items_.push_back(std::move(item));
	}
	changed_.notify_all();
	std::unique_lock lock(mutex_);
	changed_.wait_for(lock, std::chrono::milliseconds(kOpenMs), [&] { return opened_said_ || failed_ || !connected_; });
	if (!opened_said_ || !opened_ok_) {
		const std::string words = opened_said_ ? opened_words_ : failed_ ? error_ : "it did not say whether it could play " + fmt.describe();
		if (error) *error = named_held() + ": " + words;
		if (opened_said_) {
			failed_ = true;
			retry_ = opened_retry_;
			error_ = *error;
		}
		return false;
	}
	open_ = true;
	return true;
}

void EndpointOutput::close() {
	if (!open_.exchange(false)) return;
	uint32_t generation;
	{
		std::lock_guard lock(mutex_);
		generation = ++generation_;
		std::erase_if(items_, [](const Item& i) { return i.kind == Kind::Samples || i.kind == Kind::Finish || i.kind == Kind::Softly; });
		queued_bytes_ = 0;
		sent_ = 0;
		Item item{Kind::Close};
		item.n = stream_;
		items_.push_back(std::move(item));
	}
	changed_.notify_all();
	wire::Writer w;
	w.u32(generation);
	tell(Kind::Discard, w);
}

bool EndpointOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	const double bps = bytes_per_second();
	const size_t limit = std::max<size_t>(kPiece, (size_t)(options_.queue_seconds * bps));
	while (bytes > 0) {
		std::unique_lock lock(mutex_);
		if (failed_ || !open_ || (open_ && status_.failed)) return false;
		if (abort.load()) return false;
		if (queued_bytes_ >= limit) {
			changed_.wait_for(lock, std::chrono::milliseconds(10));
			continue;
		}
		const size_t n = std::min(bytes, limit - queued_bytes_);
		if (items_.empty() || items_.back().kind != Kind::Samples || items_.back().generation != generation_ || items_.back().bytes.size() >= kPiece) {
			Item item{Kind::Samples};
			item.generation = generation_;
			items_.push_back(std::move(item));
		}
		std::vector<uint8_t>& to = items_.back().bytes;
		to.insert(to.end(), data, data + n);
		queued_bytes_ += n;
		written_ += n;
		written_since_finish_ = true;
		data += n;
		bytes -= n;
		changed_.notify_all();
	}
	return true;
}

void EndpointOutput::finish() {
	std::lock_guard lock(mutex_);
	Item item{Kind::Finish};
	item.generation = generation_;
	item.n = ++finish_n_;
	items_.push_back(std::move(item));
	written_since_finish_ = false;
	changed_.notify_all();
}

bool EndpointOutput::finished() const {
	std::lock_guard lock(mutex_);
	return finish_n_ > 0 && !written_since_finish_ && status_.stream == stream_ && status_.generation == generation_ && status_.finish == finish_n_ &&
	       status_.finished;
}

void EndpointOutput::discard() {
	uint32_t generation;
	{
		std::lock_guard lock(mutex_);
		generation = ++generation_;
		std::erase_if(items_, [](const Item& i) { return i.kind == Kind::Samples || i.kind == Kind::Finish || i.kind == Kind::Softly; });
		queued_bytes_ = 0;
		sent_ = 0;
		base_ = written_;
		written_since_finish_ = false;
		finish_n_ = 0;
	}
	changed_.notify_all();
	wire::Writer w;
	w.u32(generation);
	tell(Kind::Discard, w);
}

void EndpointOutput::set_paused(bool paused) {
	wire::Writer w;
	w.u8(paused ? 1 : 0);
	tell(Kind::Pause, w);
}

double EndpointOutput::bytes_per_second() const { return format_.frame_rate() * (double)format_.frame_bytes(); }

uint64_t EndpointOutput::written_bytes() const {
	std::lock_guard lock(mutex_);
	return written_;
}

uint64_t EndpointOutput::played_bytes() const {
	std::lock_guard lock(mutex_);
	if (status_.stream != stream_ || status_.generation != generation_) return base_;
	return base_ + std::min<uint64_t>(status_.played, written_ - base_);
}

double EndpointOutput::starved_seconds() const {
	std::lock_guard lock(mutex_);
	return status_.starved;
}

DeviceCaps EndpointOutput::capabilities() const {
	auto* self = const_cast<EndpointOutput*>(this);
	if (!self->connect(nullptr)) return {};
	std::unique_lock lock(mutex_);
	if (now_ms() - caps_at_ms_ < 2000) return caps_;
	const uint32_t seq = caps_seq_;
	lock.unlock();
	wire::Writer w;
	tell(Kind::AskCaps, w);
	lock.lock();
	changed_.wait_for(lock, std::chrono::milliseconds(2000), [&] { return caps_seq_ != seq || !connected_; });
	return caps_;
}

bool EndpointOutput::failed() const {
	std::lock_guard lock(mutex_);
	return failed_ || (open_ && status_.stream == stream_ && status_.failed);
}

std::string EndpointOutput::last_error() const {
	std::lock_guard lock(mutex_);
	if (failed_) return error_;
	if (status_.failed) return named_held() + ": " + status_.error;
	return {};
}

bool EndpointOutput::can_retry() const {
	std::lock_guard lock(mutex_);
	return failed_ ? retry_ : status_.can_retry;
}

std::string EndpointOutput::moved() const {
	std::lock_guard lock(mutex_);
	return failed_ ? std::string() : status_.moved;
}

bool EndpointOutput::set_gain(double linear) {
	{
		std::lock_guard lock(sending_);
		gain_ = linear;
	}
	wire::Writer w;
	w.f64(linear);
	tell(Kind::Gain, w);
	return linear == 1.0 || format_.kind == SampleKind::PCM;
}

void EndpointOutput::begin_softly() {
	std::lock_guard lock(mutex_);
	Item item{Kind::Softly};
	item.generation = generation_;
	items_.push_back(std::move(item));
	changed_.notify_all();
}

OutputPath EndpointOutput::path() const {
	std::lock_guard lock(mutex_);
	OutputPath p = path_;
	const std::string where = "Arietta's endpoint \"" + endpoint_name_ + "\" over the network, every byte checked on arrival";
	p.text = p.text.empty() ? "to " + where : p.text + "; on " + where;
	return p;
}

std::string EndpointPlace::where() const {
	return port == endpoint::kPort ? host : host + ":" + std::to_string(port);
}

bool parse_endpoint_where(const std::string& where, EndpointPlace& place) {
	EndpointPlace p;
	std::string host = where;
	if (const size_t colon = where.rfind(':'); colon != std::string::npos) {
		const std::string digits = where.substr(colon + 1);
		if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos) return false;
		const int port = std::stoi(digits);
		if (port <= 0 || port > 65535) return false;
		p.port = (uint16_t)port;
		host = where.substr(0, colon);
	}
	// A name or an address of IPv4 (the endpoint listens on IPv4 only), nothing that would not
	// be one: no spaces, slashes or what a line would end at.
	if (host.empty() || host.size() > 253 || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") != std::string::npos) return false;
	p.host = host;
	place = p;
	return true;
}

bool endpoint_at(const std::string& where, const std::string& keys_file, EndpointPlace& place, std::string* why, int answer_ms) {
	EndpointPlace p;
	if (!parse_endpoint_where(where, p)) {
		if (why) *why = "\"" + where + "\" is no address";
		return false;
	}
	std::string error;
	net::Stream s = net::connect_to(p.host, p.port, answer_ms, &error);
	if (!s.valid()) {
		if (why) *why = "nothing answers at port " + std::to_string(p.port) + " (" + error + ")";
		return false;
	}
	Inbox in(s);
	Id id{};
	Nonce nonce{};
	if (!read_challenge(in, id, p.name, nonce, answer_ms, &error)) {
		if (why) *why = error;
		return false;
	}
	p.paired = read_keys(keys_file).endpoints.count(id) > 0;
	place = p;
	return true;
}

}  // namespace arietta
