// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/upnp_output.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <random>

#include "engine/http_lite.h"

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kAhead = 2.0;                 // seconds of audio kept ready for the player beyond what it has fetched
// A player is given the music at the pace it plays, with so many seconds in hand: what it holds
// is never more than that (and its first sound comes once it has what it waits for). Left to
// themselves, players fetch as fast as they can: an AV receiver took 44 seconds of DSD
// in 7, and while it did, it answered every question late and with nothing in it.
constexpr double kLead = 10.0;
// A player that has stopped has played all it was given if it was last seen playing this
// close to the end, in seconds: it is asked twice a second, and many count in whole seconds.
// (That everything was handed over says nothing: the system takes megabytes for a player that
// has long stopped reading. The first version took a player that gave up for one that had finished.)
constexpr double kNearTheEnd = 3.0;
// How often the player is asked where it is at, in milliseconds. Every question is a
// connection of its own to a small machine: once a second, and the clock in between.
constexpr int kAskEvery = 1000;
// Until the first sound of a stream has come it is asked more often (for some seconds at the
// most), so that the listener's time begins to run when the music does.
constexpr int kAskSoon = 300;
constexpr double kAskSoonFor = 6.0;
// After a jump the player is told what to play only when the listener has not jumped again
// for this long, in milliseconds: three quick presses of "next" are then one order to it.
constexpr int kSettle = 400;

double seconds_between(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }
double seconds_now() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

// What is told to a player and what it answers, written down for whoever wants to see why a
// player does not do as it is told: ARIETTA_PLAYER_LOG=FILE. Without it nothing is written.
class Talk {
public:
	static Talk& log() {
		static Talk one;
		return one;
	}
	bool on() const { return file_ != nullptr; }
	void line(const char* format, ...) {
		if (file_ == nullptr) return;
		char text[1024];
		va_list args;
		va_start(args, format);
		std::vsnprintf(text, sizeof text, format, args);
		va_end(args);
		std::lock_guard lock(mutex_);
		std::fprintf(file_, "%9.3f  %s\n", seconds_between(from_, Clock::now()), text);
		std::fflush(file_);
	}

private:
	Talk() {
		const char* path = std::getenv("ARIETTA_PLAYER_LOG");
		if (path != nullptr && *path != 0) file_ = std::fopen(path, "a");
		line("--- what Arietta tells a player on the network, and what the player answers (seconds, then what happened)");
	}
	std::FILE* file_ = nullptr;
	std::mutex mutex_;
	Clock::time_point from_ = Clock::now();
};

void put_le(std::vector<uint8_t>& out, uint32_t v, int bytes) {
	for (int i = 0; i < bytes; ++i) out.push_back((uint8_t)(v >> (8 * i)));
}

// The header of a WAV file whose end is not known yet: the lengths say "as long as it goes".
std::vector<uint8_t> wav_header(unsigned channels, uint32_t rate, unsigned bits) {
	std::vector<uint8_t> h;
	const unsigned frame = channels * bits / 8;
	h.insert(h.end(), {'R', 'I', 'F', 'F'});
	put_le(h, 0xFFFFFFFFu, 4);
	h.insert(h.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
	put_le(h, 16, 4);
	put_le(h, 1, 2);                           // whole-number samples
	put_le(h, channels, 2);
	put_le(h, rate, 4);
	put_le(h, rate * frame, 4);
	put_le(h, frame, 2);
	put_le(h, bits, 2);
	h.insert(h.end(), {'d', 'a', 't', 'a'});
	put_le(h, 0xFFFFFFFFu, 4);
	return h;
}

std::string rate_words(uint32_t rate) {
	char text[32];
	if (rate % 1000 == 0) std::snprintf(text, sizeof text, "%u kHz", rate / 1000);
	else std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
	return text;
}

std::string a_name() {
	std::random_device random;
	char text[20];
	std::snprintf(text, sizeof text, "%08x%08x", (unsigned)random(), (unsigned)random());
	return text;
}

// "192.168.1.20" as the network it is on, for the words about a firewall.
std::string network_of(const std::string& address) {
	const size_t dot = address.rfind('.');
	return dot == std::string::npos ? address : address.substr(0, dot) + ".0/24";
}

}  // namespace

UpnpOutput::UpnpOutput(Options options) : options_(std::move(options)), player_(options_.player), asked_what_it_takes_(!options_.player.takes.empty()) {}

UpnpOutput::~UpnpOutput() {
	close();
	stop_ = true;
	changed_.notify_all();
	// No more answers at the door (this waits for those that are being given to end, which they
	// do when they see `stop_`), and the door itself is closed if nobody else answers there.
	at_the_door_.reset();
	door_.reset();
	if (watcher_.joinable()) watcher_.join();
}

std::string UpnpOutput::by() const { return options_.by.empty() ? std::string() : " by " + options_.by; }
int UpnpOutput::most_plain() const { return options_.bare_too ? 2 : 1; }
bool UpnpOutput::bare() const { return options_.send_as == "l16" || plainer_ >= 2; }
uint32_t UpnpOutput::top_rate() const { return bare() || plainer_ >= 1 ? std::min<uint32_t>(48000, options_.highest_rate) : options_.highest_rate; }
unsigned UpnpOutput::top_bits() const { return bare() || plainer_ >= 1 ? 16 : options_.most_bits; }

namespace {

// The names a kind of DSD file goes by among players, the likeliest first.
const char* const kDsfKinds[] = {"audio/x-dsf", "audio/dsf", "audio/x-dsd", "audio/dsd"};
const char* const kDffKinds[] = {"audio/x-dff", "audio/dff"};

std::string kind_it_takes(const UpnpPlayer& player, const std::string& form) {
	if (form == "dsf") {
		for (const char* kind : kDsfKinds)
			if (player.takes_kind(kind)) return kind;
	} else {
		for (const char* kind : kDffKinds)
			if (player.takes_kind(kind)) return kind;
	}
	return {};
}

std::string dsd_name(uint32_t rate) { return "DSD" + std::to_string(dsd_multiple(rate)); }

}  // namespace

std::string UpnpOutput::kind() const {
	if (fmt_.kind == SampleKind::DSD) return kind_it_takes(player_, form_);
	if (bare()) return "audio/L16;rate=" + std::to_string(fmt_.rate) + ";channels=" + std::to_string(fmt_.channels);
	return "audio/wav";
}

std::string UpnpOutput::ending() const { return fmt_.kind == SampleKind::DSD ? "." + form_ : bare() ? ".pcm" : ".wav"; }

std::vector<uint8_t> UpnpOutput::beginning() const {
	if (fmt_.kind == SampleKind::DSD) return form_ == "dsf" ? dsf_stream_header(fmt_.channels, fmt_.rate) : dsdiff_stream_header(fmt_.channels, fmt_.rate);
	return bare() ? std::vector<uint8_t>() : wav_header(fmt_.channels, fmt_.rate, wire_bits_);
}

size_t UpnpOutput::wire_unit() const {
	if (fmt_.kind == SampleKind::DSD) return form_ == "dsf" ? DsfBlocks::kBlock * fmt_.channels : fmt_.channels;
	return wire_frame_;
}

double UpnpOutput::frames_per_second() const { return fmt_.kind == SampleKind::DSD ? fmt_.rate / 8.0 : (double)fmt_.rate; }

std::string UpnpOutput::what_goes_out() const {
	if (fmt_.kind == SampleKind::DSD) return dsd_name(fmt_.rate) + " as a " + (form_ == "dsf" ? "DSF" : "DSDIFF") + " stream";
	return std::string(bare() ? "bare samples" : "WAV") + ", " + rate_words(fmt_.rate) + ", " + std::to_string(wire_bits_) + " bits";
}

std::vector<std::string> UpnpOutput::dsd_forms(uint32_t rate, std::string* why) const {
	const auto say = [&](const std::string& what) {
		if (why) *why = what;
		return std::vector<std::string>{};
	};
	if (options_.dsd_as == "off") return say("DSD is not sent as DSD to this network player");
	if (rate > options_.highest_dsd) return say(dsd_name(rate) + " is above what is sent to this network player as DSD");
	std::vector<std::string> forms;
	for (const char* form : {"dsf", "dff"})
		if ((options_.dsd_as == "auto" || options_.dsd_as == form) && !kind_it_takes(player_, form).empty()) forms.push_back(form);
	if (forms.empty()) return say(player_.name + " does not say that it takes DSD");
	// The form it has played before comes first; those it did not play at this rate are left out.
	std::stable_sort(forms.begin(), forms.end(), [&](const std::string& a, const std::string& b) { return a == proven_ && b != proven_; });
	forms.erase(std::remove_if(forms.begin(), forms.end(), [&](const std::string& form) {
		            return std::find(not_played_.begin(), not_played_.end(), std::make_pair(form, rate)) != not_played_.end();
	            }), forms.end());
	if (forms.empty()) return say(player_.name + " says it takes DSD and did not play " + dsd_name(rate) + " when it was sent it");
	return forms;
}

// Which kinds of audio the player says it takes: asked once, when DSD is to go to it.
void UpnpOutput::learn_what_it_takes() {
	{
		std::lock_guard lock(mutex_);
		if (asked_what_it_takes_ || player_.description.empty()) return;
		asked_what_it_takes_ = true;
	}
	UpnpPlayer asked;
	bool answered = false;
	{
		std::lock_guard one(talk_);
		answered = upnp_describe(player_.description, asked, nullptr, true);
	}
	std::lock_guard lock(mutex_);
	// Given up in the middle (net::GiveUp), it has not said anything: it is asked again the next time.
	if (net::given_up() && asked.takes.empty()) asked_what_it_takes_ = false;
	else if (answered) player_.takes = asked.takes;
}

UpnpAnswer UpnpOutput::tell(const std::string& action, std::vector<std::pair<std::string, std::string>> with, int timeout_ms) {
	std::lock_guard one(talk_);
	// Whoever waits for an output to open may give that up (net::GiveUp): a question then, never an
	// order, whose answer is waited for (a receiver left alone in the middle of one hung).
	static const std::atomic<bool> never{false};
	std::optional<net::GiveUp> seen_through;
	if (action.rfind("Get", 0) != 0) seen_through.emplace(never);
	const Clock::time_point from = Clock::now();
	UpnpAnswer answer = options_.talk ? options_.talk->tell(action, with, timeout_ms) : upnp_tell(player_.transport, player_.transport_kind, action, with, timeout_ms);
	Talk& log = Talk::log();
	if (log.on()) {
		std::string said = "ok", about;
		if (!answer.ok) said = "NO: " + answer.what;
		else if (action == "GetTransportInfo") said = answer.value("CurrentTransportState") + " " + answer.value("CurrentTransportStatus");
		else if (action == "GetPositionInfo")
			said = "RelTime " + answer.value("RelTime") + ", AbsTime " + answer.value("AbsTime") + ", TrackDuration " + answer.value("TrackDuration") + ", TrackURI " + answer.value("TrackURI");
		// An answer without what was asked for: as it came (the first of it), to see what it is.
		const bool blank = answer.ok && ((action == "GetTransportInfo" && answer.value("CurrentTransportState").empty()) || (action == "GetPositionInfo" && answer.value("RelTime").empty()));
		if (blank) {
			std::string body = answer.body.substr(0, 600);
			for (char& c : body)
				if (c == '\r' || c == '\n' || c == '\t') c = ' ';
			said += " (HTTP " + std::to_string(answer.status) + ", " + std::to_string(answer.body.size()) + " bytes: \"" + body + "\")";
		}
		for (const auto& [name, value] : with)
			if (name == "CurrentURI") about = " " + value;
		log.line("%s%s -> %s  [%d ms]", action.c_str(), about.c_str(), said.c_str(), (int)(seconds_between(from, Clock::now()) * 1000));
	}
	return answer;
}

std::string UpnpOutput::state_now(int timeout_ms, std::string* own_address) {
	const UpnpAnswer info = tell("GetTransportInfo", {{"InstanceID", "0"}}, timeout_ms);
	if (own_address && !info.own_address.empty()) *own_address = info.own_address;
	return info.ok ? info.value("CurrentTransportState") : std::string();
}

// The player is told to stop and has stopped when this returns (or two and a half seconds
// have passed, or it answers nothing): what comes next finds it at rest.
void UpnpOutput::stop_player() {
	// Seen through as a whole, whoever gives up waiting for the output (net::GiveUp): the wait is
	// part of the order. Told what to play next while it is still stopping, a receiver hung once.
	static const std::atomic<bool> never{false};
	const net::GiveUp seen_through(never);
	tell("Stop");
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(2500);
	while (Clock::now() < until && !stop_) {
		const std::string state = state_now(1500);
		if (state.empty() || state == "STOPPED" || state == "NO_MEDIA_PRESENT") break;
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
}

DeviceCaps UpnpOutput::capabilities() const {
	DeviceCaps caps;
	caps.id = player_.id;
	caps.name = player_.name;
	caps.hardware = true;
	std::lock_guard lock(mutex_);
	for (const uint32_t rate : {44100u, 48000u, 88200u, 96000u, 176400u, 192000u})
		if (rate <= top_rate()) caps.rates.push_back(rate);
	if (caps.rates.empty()) caps.rates.push_back(44100);
	caps.max_bits = top_bits() <= 16 ? 16 : 24;
	caps.channels = 2;
	// Players on the network take two channels when they are sent a stream: receivers too, which
	// have more loudspeakers (one receiver's manual lists every kind of file "2-channel" for its network
	// player, DSD included).
	caps.channels_why = (player_.name.empty() ? std::string("a network player") : player_.name) + " is sent two channels over the network (network players take no more)";
	DeviceLayout stereo;
	stereo.channels = 2;
	stereo.speakers[0] = Channel::FL;
	stereo.speakers[1] = Channel::FR;
	caps.layouts.push_back(stereo);
	// DSD as DSD, as far as the player has said and shown.
	for (const uint32_t rate : {2822400u, 5644800u, 11289600u, 22579200u})
		if (!dsd_forms(rate).empty()) caps.dsd_rates.push_back(rate);
	return caps;
}

void UpnpOutput::fail(const std::string& why) {
	// The mutex is held.
	if (failed_) return;
	failed_ = true;
	error_ = why;
	Talk::log().line("given up: %s", why.c_str());
	changed_.notify_all();
}

bool UpnpOutput::open(const AudioFormat& fmt, std::string* error) {
	const auto no = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	close();
	if (fmt.kind == SampleKind::Coded) return no("a coded stream is not sent to a player on the network");
	if (!player_.usable()) {
		if (player_.description.empty()) return no("no network player is chosen");
		// Known by its address so far: what it says of itself is asked for now.
		const std::string name = player_.name;
		UpnpPlayer described;
		std::string why;
		{
			std::lock_guard one(talk_);
			if (!upnp_describe(player_.description, described, &why, false)) return no((name.empty() ? std::string("The network player") : name) + " cannot be reached: " + why);
		}
		if (described.name.empty()) described.name = name;
		std::lock_guard lock(mutex_);
		player_ = described;
	}
	const bool dsd = fmt.kind == SampleKind::DSD;
	if (dsd) {
		if (fmt.channels != 2) return no("a network player is sent DSD in two channels");
		if (options_.dsd_as != "off") learn_what_it_takes();
		std::lock_guard lock(mutex_);
		std::string why;
		if (dsd_forms(fmt.rate, &why).empty()) return no(why);
	} else {
		if (fmt.channels < 1 || fmt.channels > 2) return no("a network player is sent two channels");
		if (fmt.rate > top_rate()) return no("the rate is above what is sent to this network player");
	}
	// The port the player comes to. The one that was asked for, so that a firewall can be told
	// about it once; any other if that one is taken (a second Arietta playing to a player).
	if (!door_) {
		std::string why;
		door_ = LanDoor::open(options_.port, options_.only_here, &why);
		if (!door_) door_ = LanDoor::open(0, options_.only_here, &why);
		if (!door_) return no(why);
		at_the_door_ = door_->answer("/stream/", [this](net::Stream& connection, const HttpRequest& request) { answer(connection, request); });
		watcher_ = std::thread([this] { watch(); });
	}
	// As it is; and if the player refuses that, plainer, as long as this audio can go out that way.
	bool asked_again = false;
	for (;;) {
	{
		std::lock_guard lock(mutex_);
		fmt_ = fmt;
		retry_ = false;
		dither_.reset();
		if (dsd) {
			// The bits as they are, in the form of a DSD file: the first form left to try.
			const std::vector<std::string> forms = dsd_forms(fmt.rate);
			if (forms.empty()) return no(player_.name + " did not play " + dsd_name(fmt.rate) + " when it was sent it");
			form_ = forms.front();
			blocks_ = DsfBlocks(fmt.channels);
			wire_bits_ = 1;
			wire_frame_ = fmt.channels;
		} else {
			form_.clear();
			wire_bits_ = top_bits() <= 16 || fmt.pcm == PcmFormat::S16 ? 16 : 24;
			wire_frame_ = (size_t)fmt.channels * wire_bits_ / 8;
			// More bits than go out (a file of 32, or of fractions): brought down with dither.
			const unsigned has = fmt.pcm == PcmFormat::F32 ? 32 : fmt.pcm == PcmFormat::S16 ? 16 : std::max<unsigned>(fmt.bits, 16);
			if (has > wire_bits_) dither_ = std::make_unique<Dither>(fmt.channels, wire_bits_, fmt.rate);
			volume_.configure(fmt.channels, fmt.rate, wire_bits_ == 16 ? VolumeKernel::Container::S16 : VolumeKernel::Container::S24_3, std::min(has, wire_bits_));
			volume_.set_device_bits(wire_bits_);
			volume_.settle();
			volume_.fade_reset();
		}
		written_ = before_ = in_stream_ = 0;
		failed_ = false;
		error_.clear();
		moved_.clear();
		paused_ = false;
		open_ = true;
	}
	{
		std::lock_guard lock(mutex_);
		new_stream(Clock::now());
		announcing_ = true;
	}
	std::string why;
	if (announce(&why)) return true;
	close();
	bool again = false;
	{
		std::lock_guard lock(mutex_);
		if (refused_ && plays_well()) {
			// It has played such a stream before: the no is not about the audio (it is busy with
			// something). Once more the same.
			again = !asked_again;
			asked_again = true;
		} else if (dsd && refused_) {
			// It says it takes DSD and said no to this: the other form, if there is one.
			not_played_.emplace_back(form_, fmt.rate);
			again = !dsd_forms(fmt.rate).empty();
		} else if (!dsd && refused_ && plainer_ < most_plain() && options_.send_as != "l16") {
			++plainer_;
			again = fmt.rate <= top_rate();
			if (!again) why += "; at the next try it is sent nothing above 48 kHz and 16 bits";
		}
	}
	if (!again) return no(why);
	}
}

bool UpnpOutput::can_retry() const {
	std::lock_guard lock(mutex_);
	return retry_;
}

std::string UpnpOutput::moved() const {
	std::lock_guard lock(mutex_);
	return moved_;
}

bool UpnpOutput::plays_well() const { return std::find(well_.begin(), well_.end(), what_goes_out()) != well_.end(); }

// A new stream under a name of its own: what is written from now on goes into it. The mutex
// is held. The player is told about it at `tell_at` (`announce`).
void UpnpOutput::new_stream(Clock::time_point tell_at) {
	++stream_;
	name_ = a_name();
	log_ = beginning();
	header_bytes_ = log_.size();
	blocks_.clear();
	log_from_ = 0;
	sent_ = 0;
	ending_ = false;
	over_ = false;
	played_all_ = false;
	came_ = false;
	in_stream_ = 0;
	before_ = written_;
	const Clock::time_point now = Clock::now();
	began_ = idle_since_ = answered_ = filling_since_ = now;
	state_.clear();
	place_.begin(seconds_now());
	from_ = 0;
	shift_ = 0;
	oldest_ = fetches_ + 1;
	fetching_ = 0;
	let_go_at_ = -1;
	rested_ = went_on_ = false;
	reached_ = in_hand_ = usual_ = hands_ = 0;
	looks_ = 0;
	stopped_within_ = -1;
	went_ = false;
	went_at_ = short_at_ = Clock::time_point();
	sent_seen_ = got_ = 0;
	ours_ = left_ = false;
	other_since_ = now;
	pace_started_ = false;
	pace_seconds_ = 0;
	live_ = true;
	told_ = false;
	announce_at_ = tell_at;
	next_ask_ = std::min(next_ask_, tell_at);
	Talk::log().line("a stream begins here: %s%s (%s); the player is to be told in %d ms", name_.c_str(), ending().c_str(), what_goes_out().c_str(),
	                 (int)std::max(0.0, seconds_between(now, tell_at) * 1000));
	changed_.notify_all();
}

// The player is told to play the stream that began here.
//
// **How a player is spoken to** (learnt on a receiver whose network part stopped answering
// for good when a stream was changed under it): one thing at a time (`tell`); it is asked what
// it is doing before it is told anything; if it is playing, it is told to stop and has
// stopped before it is told what to play next; and a stream is ended here only after the
// player has let go of it (`end_stream`).
//
// Whoever calls has set `announcing_` (with the mutex held), so that only one of our threads
// does this for a stream; it is taken back here.
bool UpnpOutput::announce(std::string* error) {
	const UpnpPlayer& player = player_;
	const auto done = [&](bool ok, const std::string& why, bool refused) {
		std::lock_guard lock(mutex_);
		announcing_ = false;
		if (ok) {
			told_ = true;
			const Clock::time_point now = Clock::now();
			began_ = idle_since_ = answered_ = filling_since_ = ordered_at_ = now;
			place_.begin(seconds_now());
			next_ask_ = now + std::chrono::milliseconds(kAskSoon);
		} else {
			live_ = false;
			told_ = false;
			++stream_;
			refused_ = refused;
			if (error) *error = why;
		}
		changed_.notify_all();
		return ok;
	};
	{
		std::lock_guard lock(mutex_);
		refused_ = false;
	}
	// What it is doing, and which of this computer's addresses it is reached from.
	std::string own = options_.own_address;
	UpnpAnswer asked = tell("GetTransportInfo", {{"InstanceID", "0"}}, 3000);
	if (!asked.ok) asked = tell("GetTransportInfo", {{"InstanceID", "0"}}, 3000);       // once more: a question can get lost
	if (own.empty()) own = asked.own_address;
	const std::string state = asked.ok ? asked.value("CurrentTransportState") : std::string();
	if (state.empty() || own.empty())
		return done(false, player.name + " cannot be reached (" + (asked.what.empty() ? "it answers nothing that makes sense" : asked.what) + "). If it stays that way, switch it off and on: its network part may have stopped", false);
	if (state != "STOPPED" && state != "NO_MEDIA_PRESENT") stop_player();
	// Wanted no longer (net::GiveUp): then it is not told to play what would be stopped at once.
	if (net::given_up()) return done(false, player.name + " was asked no longer", false);
	std::string address, described;
	{
		std::lock_guard lock(mutex_);
		own_address_ = own;
		address = "http://" + own_address_ + ":" + std::to_string(door_->port()) + "/stream/" + name_ + ending();
		described = upnp_item(address, kind(), "Arietta");
	}
	UpnpAnswer said = tell("SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", described}}, 5000);
	if (said.ok) said = tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}}, 5000);
	if (!said.ok) {
		std::string what;
		{
			std::lock_guard lock(mutex_);
			what = what_goes_out();
		}
		// It answered, and the answer was no; or it could not be reached.
		return done(false, player.name + " did not take what it was sent (" + what + "): " + said.what, said.status != 0);
	}
	return done(true, {}, false);
}

// The end of a stream. With `tell_player`, the player is told to stop and has let go of the
// stream before it is ended here: ended under a player that is in the middle of it, and the
// order to stop a moment behind, is what the first version did.
void UpnpOutput::end_stream(bool tell_player) {
	bool was_told = false;
	{
		std::unique_lock lock(mutex_);
		// One of our threads may be telling the player about this stream just now: that first.
		changed_.wait(lock, [&] { return !announcing_; });
		was_told = live_ && told_ && !left_;
		if (live_)
			Talk::log().line("the stream ends here (%s): written %.2f s, fetched %.2f s, heard %.2f s", !told_ ? "the player was never told of it" : left_ ? "the player is left to what it does now" : tell_player ? "the player is told to stop first" : "it has run out",
			                 (double)in_stream_ / std::max(1.0, bytes_per_second()), fetched_seconds(), heard_seconds());
	}
	// (A player that was never told of the stream has nothing to stop.)
	if (was_told && tell_player) stop_player();
	{
		std::lock_guard lock(mutex_);
		live_ = false;
		told_ = false;
		++stream_;
		log_.clear();
		blocks_.clear();
		log_from_ = sent_ = 0;
		ending_ = false;
		over_ = false;
		played_all_ = false;
		before_ = written_;                        // what was not heard counts as heard: it is gone
		in_stream_ = 0;
	}
	changed_.notify_all();
}

void UpnpOutput::close() {
	{
		std::lock_guard lock(mutex_);
		if (!open_) return;
	}
	end_stream(true);
	std::lock_guard lock(mutex_);
	open_ = false;
}

bool UpnpOutput::is_open() const {
	std::lock_guard lock(mutex_);
	return open_;
}

// The samples as they go out: whole numbers of 16 or 24 bits, the lowest byte first (the
// highest first for bare samples, as their kind has it).
std::vector<uint8_t> UpnpOutput::for_the_wire(const uint8_t* data, size_t bytes) {
	if (fmt_.kind == SampleKind::DSD) {
		// The bits as they are: for a DSDIFF stream in the order Arietta holds them, for a DSF
		// stream in its blocks (what does not fill one yet is held until more comes, or the end).
		std::vector<uint8_t> out;
		if (form_ == "dsf") blocks_.put(data, bytes, out);
		else out.assign(data, data + bytes);
		return out;
	}
	const size_t each = fmt_.pcm == PcmFormat::S16 ? 2 : 4;
	const size_t samples = bytes / each;
	const size_t out_each = wire_bits_ / 8;
	std::vector<uint8_t> out(samples * out_each);
	if (dither_) {
		doubles_.resize(samples);
		ints_.resize(samples);
		for (size_t i = 0; i < samples; ++i) {
			if (fmt_.pcm == PcmFormat::F32) {
				float v;
				std::memcpy(&v, data + i * 4, 4);
				doubles_[i] = v;
			} else if (fmt_.pcm == PcmFormat::S32) {
				int32_t v;
				std::memcpy(&v, data + i * 4, 4);
				doubles_[i] = v / 2147483648.0;
			} else {
				int16_t v;
				std::memcpy(&v, data + i * 2, 2);
				doubles_[i] = v / 32768.0;
			}
		}
		dither_->process(doubles_.data(), samples / fmt_.channels, ints_.data());
		for (size_t i = 0; i < samples; ++i)
			for (size_t b = 0; b < out_each; ++b) out[i * out_each + b] = (uint8_t)((uint32_t)ints_[i] >> (8 * b));
	} else if (fmt_.pcm == PcmFormat::S16) {
		std::memcpy(out.data(), data, samples * 2);
	} else {
		// 24 bits at the top of 32: the three bytes that hold them.
		for (size_t i = 0; i < samples; ++i) std::memcpy(out.data() + i * 3, data + i * 4 + 1, 3);
	}
	volume_.process(out.data(), samples / fmt_.channels);
	if (bare())
		for (size_t i = 0; i + 1 < out.size(); i += 2) std::swap(out[i], out[i + 1]);
	return out;
}

bool UpnpOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	{
		std::unique_lock lock(mutex_);
		if (!open_ || failed_) return false;
		// It has all gone out just now, and its end, while more was on its way here: the last of
		// it is heard first.
		while (live_ && over_ && !asked_ && !played_out()) {
			changed_.wait_for(lock, std::chrono::milliseconds(20));
			if (!open_ || failed_ || abort.load()) return false;
		}
		if (!live_ || over_) {
			// After a jump, or when music comes again after the end of what there was: a new
			// stream. After a jump the player hears of it a moment later (see kSettle).
			if (live_) {
				lock.unlock();
				end_stream(false);
				lock.lock();
			}
			new_stream(std::max(Clock::now(), jumped_at_ + std::chrono::milliseconds(kSettle)));
		}
	}
	const std::vector<uint8_t> wire = for_the_wire(data, bytes);
	std::unique_lock lock(mutex_);
	const size_t room = (size_t)(kAhead * frames_per_second()) * wire_frame_;
	for (;;) {
		if (!open_ || failed_ || abort.load()) return false;
		if (live_ && !told_ && !announcing_ && Clock::now() >= announce_at_) {
			announcing_ = true;
			lock.unlock();
			std::string why;
			const bool told = announce(&why);
			lock.lock();
			if (!told) {
				fail(why);
				return false;
			}
			continue;
		}
		// Room for it: not more than a couple of seconds beyond what a player has fetched. (A
		// player may take nothing for as long as somebody likes, paused at its own remote: what
		// is asked here meanwhile is not kept waiting for it.)
		if (log_from_ + log_.size() - sent_ < room || asked_ || there_) break;
		changed_.wait_for(lock, std::chrono::milliseconds(50));
	}
	log_.insert(log_.end(), wire.begin(), wire.end());
	// What a player has long since fetched is let go, a mebibyte at a time: each time, all that is
	// kept moves (16 MiB, which done at every write was most of what this output cost).
	if (sent_ > log_from_ + kReplay + (1u << 20)) {
		const size_t gone = (size_t)(sent_ - kReplay - log_from_);
		log_.erase(log_.begin(), log_.begin() + (ptrdiff_t)gone);
		log_from_ += gone;
	}
	ending_ = false;
	played_all_ = false;
	written_ += bytes;
	in_stream_ += bytes;
	changed_.notify_all();
	return true;
}

void UpnpOutput::asked(bool waiting) {
	asked_ = waiting;
	if (waiting) changed_.notify_all();
}

void UpnpOutput::finish() {
	bool tell_now = false;
	{
		std::lock_guard lock(mutex_);
		// The last block of a DSF stream is filled up with DSD silence (a hundredth of a second at most).
		if (open_ && live_ && fmt_.kind == SampleKind::DSD && form_ == "dsf") blocks_.finish(log_);
		ending_ = true;
		// A piece so short that the player has not been told of it yet: now.
		tell_now = open_ && live_ && !told_ && !announcing_ && !failed_;
		if (tell_now) announcing_ = true;
		changed_.notify_all();
	}
	if (tell_now) {
		std::string why;
		if (!announce(&why)) {
			std::lock_guard lock(mutex_);
			fail(why);
		}
	}
}

// The pace the music is given at (see kLead), in bytes of the stream.
uint64_t UpnpOutput::paced_limit() const {
	if (!pace_started_) return header_bytes_ + (uint64_t)(kLead * frames_per_second()) * wire_frame_;
	const double seconds = pace_seconds_ + (!paused_ ? seconds_between(pace_at_, Clock::now()) : 0.0) + kLead;
	return header_bytes_ + (uint64_t)(seconds * frames_per_second()) * wire_frame_;
}

// What the player has come for, in seconds of the stream: it cannot have heard more.
double UpnpOutput::fetched_seconds() const { return in_seconds(sent_); }

double UpnpOutput::in_seconds(uint64_t place) const {
	const double per_second = frames_per_second() * (double)wire_frame_;
	return per_second > 0 && place > header_bytes_ ? (double)(place - header_bytes_) / per_second : 0.0;
}

double UpnpOutput::heard_seconds() const { return told_ ? from_ + place_.at(seconds_now(), std::max(0.0, fetched_seconds() - from_)) : 0.0; }

double UpnpOutput::bytes_per_second() const { return frames_per_second() * fmt_.frame_bytes(); }

uint64_t UpnpOutput::written_bytes() const {
	std::lock_guard lock(mutex_);
	return written_;
}

uint64_t UpnpOutput::played_bytes() const {
	std::lock_guard lock(mutex_);
	if (!live_ || !told_) return before_;
	if (played_all_) return before_ + in_stream_;
	const size_t frame = std::max<size_t>(1, fmt_.frame_bytes());
	const uint64_t heard = (uint64_t)(heard_seconds() * frames_per_second()) * frame;
	return before_ + std::min(in_stream_, heard);
}

void UpnpOutput::over_now() {
	over_at_ = Clock::now();
	over_left_ = std::max(0.0, (double)in_stream_ / std::max(1.0, bytes_per_second()) - heard_seconds());
}

bool UpnpOutput::holds(uint64_t bytes) const { return open_ && live_ && fmt_.kind == SampleKind::PCM && !bare() && log_from_ + log_.size() >= bytes; }

bool UpnpOutput::needs_layout_update() const {
	std::lock_guard lock(mutex_);
	return (open_ && live_ && over_) || holds(options_.longest_wav / 4 * 3);
}

bool UpnpOutput::full() const {
	std::lock_guard lock(mutex_);
	return holds(options_.longest_wav);
}

bool UpnpOutput::finished() const {
	std::lock_guard lock(mutex_);
	return played_out();
}

bool UpnpOutput::played_out() const {
	if (!open_ || !live_) return true;
	if (!ending_ || !told_) return false;
	if (played_all_) return true;
	const size_t frame = std::max<size_t>(1, fmt_.frame_bytes());
	const uint64_t heard = (uint64_t)(heard_seconds() * frames_per_second()) * frame;
	// The player says it has got to the end (to the frame, but for the rounding of its clock); or
	// everything has gone out and it says it has stopped; or, of a player that says neither, the
	// time it had left has passed and a few seconds more.
	bool done = heard + (uint64_t)(0.002 * frames_per_second()) * frame >= in_stream_;
	const double length = (double)in_stream_ / std::max(1.0, bytes_per_second());
	done = done || (over_ && !paused_ && (state_ == "STOPPED" || state_ == "NO_MEDIA_PRESENT") && reached_ + kNearTheEnd >= length);
	done = done || (over_ && !paused_ && state_ != "PAUSED_PLAYBACK" && seconds_between(over_at_, Clock::now()) > std::min(over_left_, 30.0) + 3.0);
	played_all_ = done;
	return done;
}

void UpnpOutput::discard() {
	end_stream(true);
	{
		std::lock_guard lock(mutex_);
		jumped_at_ = Clock::now();
	}
	volume_.settle();
	volume_.fade_reset();
}

void UpnpOutput::set_paused(bool paused) {
	bool live = false;
	{
		std::lock_guard lock(mutex_);
		if (paused_ == paused) return;
		// The place stands at once, whatever the player says a moment later; and so does the pace.
		stand(paused);
		there_.reset();
		live = live_ && told_;                     // (a player that has not been told of the stream yet has nothing to pause)
		if (!paused) volume_.settle();
		Talk::log().line(paused ? "pause" : "the pause ends");
	}
	// A player that cannot pause what it fetches plays on until it has nothing left, which our not
	// sending more brings about; told to play again, it goes on.
	if (live && paused) {
		tell("Pause");
	} else if (live) {
		// One that has let go of the stream meanwhile (after a while of its own, or stopped there) is
		// given a new one from the place: told to play, it would begin the old one again, or do nothing.
		const std::string state = state_now(2000);
		if (state == "STOPPED" || state == "NO_MEDIA_PRESENT") {
			std::lock_guard lock(mutex_);
			retry_ = true;
			moved_ = player_.name + " let go of the stream during the pause; it is sent the music anew from the same place";
			fail(moved_);
		} else {
			tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}});
		}
	}
	{
		std::lock_guard lock(mutex_);
		ordered_at_ = Clock::now();
	}
	changed_.notify_all();
}

void UpnpOutput::stand(bool paused) {
	place_.pause(seconds_now(), paused);
	const Clock::time_point now = Clock::now();
	if (pace_started_ && !paused_) pace_seconds_ += seconds_between(pace_at_, now);
	pace_at_ = now;
	idle_since_ = ordered_at_ = now;
	paused_ = paused;
	rested_ = false;
	if (!paused && over_) over_now();              // (what it has left it plays from now on)
}

// Where the music was when the player let go of the stream, if it did a moment ago; else where it is by
// what is known. (It is asked once a second, and our clock ran on until then.)
double UpnpOutput::left_at() const {
	const double heard = heard_seconds();
	return let_go_at_ >= 0 && heard - let_go_at_ < 3.0 ? std::min(let_go_at_, heard) : heard;
}

void UpnpOutput::done_there(bool paused) {
	if (paused_ == paused) return;
	if (paused) place_.stopped_at(seconds_now(), left_at() - from_);
	Talk::log().line(paused ? "it was paused or stopped at the player itself" : "it was set going at the player itself");
	stand(paused);
	if (!paused) volume_.settle();
	rested_ = paused;
	there_ = paused;
	there_words_.clear();
	changed_.notify_all();
}

std::optional<bool> UpnpOutput::paused_there(std::string* words) {
	std::lock_guard lock(mutex_);
	if (words && there_) *words = there_words_;
	return std::exchange(there_, std::nullopt);
}

void UpnpOutput::begins_again(uint64_t at, uint64_t fetch, Clock::time_point since) {
	const Clock::time_point now = Clock::now();
	from_ = in_seconds(at);
	Talk::log().line("  it begins again: its zero is %.2f s of the stream from now on", from_);
	oldest_ = fetch;
	fetching_ = 0;                                 // (this one is counted by who calls)
	let_go_at_ = -1;
	place_.begin(seconds_now() - seconds_between(since, now));
	sent_ = got_ = sent_seen_ = at;
	over_ = false;
	pace_started_ = true;
	pace_seconds_ = from_;
	pace_at_ = since;
	in_hand_ = usual_ = hands_ = 0;
	looks_ = 0;
	stopped_within_ = -1;
	went_ = false;
	went_at_ = short_at_ = Clock::time_point();
	began_ = idle_since_ = answered_ = filling_since_ = now;
	next_ask_ = std::min(next_ask_, now + std::chrono::milliseconds(kAskSoon));
	if (paused_) done_there(false);
}

bool UpnpOutput::failed() const {
	std::lock_guard lock(mutex_);
	return failed_;
}

std::string UpnpOutput::last_error() const {
	std::lock_guard lock(mutex_);
	return error_;
}

bool UpnpOutput::set_gain(double linear) {
	volume_.set_gain(linear);                      // kept for the PCM stream that comes
	std::lock_guard lock(mutex_);
	// DSD that goes out as DSD has no volume of ours: the player's own is its volume.
	return !(open_ && fmt_.kind == SampleKind::DSD) || linear == 1.0;
}

void UpnpOutput::begin_softly() {
	std::lock_guard lock(mutex_);
	if (fmt_.kind != SampleKind::DSD) volume_.fade_in();
}

OutputPath UpnpOutput::path() const {
	std::lock_guard lock(mutex_);
	OutputPath p;
	p.device = player_.name;
	if (fmt_.kind == SampleKind::DSD) {
		p.text = "DSD as it is to " + player_.name + " over the network" + by() + " (" + what_goes_out() + "); what the player does with it cannot be seen from here";
		p.unchanged = true;
		return p;
	}
	p.device_bits = wire_bits_;
	const double gain = volume_.gain();
	std::string text;
	if (gain != 1.0) {
		char words[64];
		if (gain <= 0) std::snprintf(words, sizeof words, "silenced by Arietta; ");
		else std::snprintf(words, sizeof words, "volume %.1f dB by Arietta; ", 20 * std::log10(gain));
		text = words;
	}
	text += (gain == 1.0 && !dither_ ? "as it is to " : "to ") + player_.name + " over the network" + by() + " (" + what_goes_out() + (dither_ || gain != 1.0 ? " with dither" : "") +
	        "); what the player does with it cannot be seen from here";
	p.text = text;
	p.unchanged = gain == 1.0 && !dither_;
	return p;
}

// One player's coming for a stream, on a thread of the door's: answered for as long as the stream goes.
void UpnpOutput::answer(net::Stream& connection, const HttpRequest& request) {
	const auto refuse = [&](int status) {
		const std::string head = http_head(status, {{"Content-Length", "0"}, {"Connection", "close"}});
		connection.write_all(head.data(), head.size(), 2000);
	};
	if (request.method != "GET" && request.method != "HEAD") return refuse(405);
	uint64_t stream = 0, at = 0, mine = 0;
	bool again = false;                            // whether this is the player beginning anew is not known yet ...
	Clock::time_point since;                       // ... it came then
	std::vector<uint8_t> first;                    // what stands at the beginning of a stream, for one who joins it later
	std::string type;
	bool partial = false;
	{
		std::lock_guard lock(mutex_);
		const std::string wanted = "/stream/" + name_ + ".";
		if (!live_ || request.target.compare(0, wanted.size(), wanted) != 0) return refuse(404);
		stream = stream_;
		type = kind();
		// "bytes=N-": on from there, if it is still kept. Without it: from the beginning, or,
		// once the beginning is no longer kept, from where the music is now, with a beginning of its own.
		const auto range = request.headers.find("range");
		if (range != request.headers.end() && range->second.compare(0, 6, "bytes=") == 0) at = std::strtoull(range->second.c_str() + 6, nullptr, 10);
		const double heard = heard_seconds();
		since = Clock::now();
		if (at > 0) {
			at += shift_;
			if (at < log_from_ || at > log_from_ + log_.size()) return refuse(416);
			partial = true;
		} else if (came_ && told_ && request.method == "GET" && heard >= 1.0) {
			// It was in the middle of the stream and asks for its beginning: paused or stopped at its
			// own remote and set going again (many can pause only what names its end, and stop and begin
			// again what does not). It goes on where the music was, and not at the beginning, with a
			// beginning of its own; and it will count from zero.
			const double place = left_at();
			first = beginning();
			const uint64_t unit = wire_unit(), end = log_from_ + log_.size();
			const auto whole = [&](uint64_t byte) { return header_bytes_ + (byte - header_bytes_) / unit * unit; };
			at = whole(header_bytes_ + (uint64_t)(place * frames_per_second()) * wire_frame_);
			if (at < log_from_) at = whole(log_from_ + unit - 1);
			at = std::min(at, whole(std::max<uint64_t>(end, header_bytes_)));
			again = true;
		} else if (log_from_ > 0) {
			first = beginning();
			at = sent_ - (sent_ - first.size()) % wire_unit();
		}
		if (!came_) {
			pace_started_ = true;
			pace_at_ = Clock::now();
		}
		came_ = true;
		ever_came_ = true;
		if (request.method == "GET") {
			mine = ++fetches_;
			// The connection it had is gone, or it was seen at rest: it begins again. Otherwise it may only be
			// looking at the stream beside playing it: that shows in a moment, by which of the two it takes from.
			if (again && (fetching_ == 0 || state_ != "PLAYING")) {
				again = false;
				shift_ = at - first.size();
				begins_again(at, mine, since);
			}
			++fetching_;
		}
		if (Talk::log().on()) {
			const auto asked = request.headers.find("range");
			const auto with = request.headers.find("user-agent");
			Talk::log().line("the player comes: %s %s%s%s, given from byte %llu on%s%s", request.method.c_str(), request.target.c_str(), asked != request.headers.end() ? ", Range: " : "",
			                 asked != request.headers.end() ? asked->second.c_str() : "", (unsigned long long)at, with != request.headers.end() ? "; it calls itself " : "",
			                 with != request.headers.end() ? with->second.c_str() : "");
		}
	}
	// Whichever way this ends: where the music was then.
	struct Leaving {
		UpnpOutput& out;
		const uint64_t stream, fetch;
		bool gone = false;                         // noted already
		void note() {                              // the mutex is held
			if (gone || fetch == 0 || out.stream_ != stream) return;
			gone = true;
			if (fetch < out.oldest_) return;
			--out.fetching_;
			if (!out.over_) out.let_go_at_ = out.heard_seconds();
		}
		~Leaving() {
			std::lock_guard lock(out.mutex_);
			note();
		}
	} leaving{*this, stream, mine};
	HttpHeaders headers = {{"Content-Type", type},
	                       {"Connection", "close"},
	                       {"Cache-Control", "no-cache"},
	                       {"transferMode.dlna.org", "Streaming"},
	                       {"contentFeatures.dlna.org", std::string(type.compare(0, 9, "audio/L16") == 0 ? "DLNA.ORG_PN=LPCM;" : "") + "DLNA.ORG_OP=00;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000"}};
	if (partial) headers.emplace_back("Content-Range", "bytes " + std::to_string(at) + "-/*");
	const std::string head = http_head(partial ? 206 : 200, headers);
	if (!connection.write_all(head.data(), head.size(), 5000) || request.method == "HEAD") return;
	if (!first.empty() && !connection.write_all(first.data(), first.size(), 5000)) return;
	const uint64_t began_at = at;
	std::vector<uint8_t> piece;
	// What is sent at the pace of the music goes in pieces of a twentieth of a second (or of 64 KiB,
	// whichever is less). Sent as soon as anything at all is due, it went a few bytes at a time, as
	// fast as the system took them, wherever a send takes longer than a frame lasts: a whole core
	// busy while a player that would take more played.
	const uint64_t step = std::min<uint64_t>(64 << 10, std::max<uint64_t>(1, (uint64_t)(frames_per_second() / 20) * wire_frame_));
	for (;;) {
		{
			std::unique_lock lock(mutex_);
			for (;;) {
				if (stop_ || stream_ != stream || mine < oldest_) return;        // the stream is no more (or the player has begun it again): the connection ends, and with it what the player was fetching
				if (connection.ended()) leaving.note();        // let go of, most likely (or only its asking is over: then it goes on taking)
				if (again && seconds_between(since, Clock::now()) > 1.0) {
					again = false;
					if (older_took_ <= since + std::chrono::milliseconds(300)) {
						shift_ = began_at - first.size();
						const uint64_t reached = at;
						begins_again(began_at, mine, since);
						fetching_ = 1;
						sent_ = std::max(sent_, reached);
					}
				}
				got_ = std::max(got_, at - std::min<uint64_t>(at, connection.unconfirmed()));
				if (at < log_from_) return;                    // fell behind what is kept: cannot be
				// At the pace of the music, with some seconds in hand.
				const uint64_t kept = log_from_ + log_.size(), limit = paced_limit();
				const bool ahead = limit < at + step;
				// A piece, or what is left of the stream if it ends with less.
				if (at < kept && (!ahead || (ending_ && limit >= kept))) break;
				if (at >= kept && ending_) {
					over_ = true;                              // all of it has gone out: the end of the stream
					over_now();
					return;
				}
				if (at >= kept) short_at_ = Clock::now();
				changed_.wait_for(lock, std::chrono::milliseconds(ahead ? 20 : 100));
			}
			const size_t from = (size_t)(at - log_from_);
			const size_t n = (size_t)std::min<uint64_t>({log_.size() - from, 64 << 10, paced_limit() - at});
			piece.assign(log_.begin() + (ptrdiff_t)from, log_.begin() + (ptrdiff_t)(from + n));
		}
		// A player takes what it has room for, and nothing at all while it is paused: that is no fault.
		size_t done = 0;
		while (done < piece.size()) {
			const long n = connection.write_some(piece.data() + done, piece.size() - done, 250);
			if (n < 0) return;
			{
				std::lock_guard lock(mutex_);
				if (stop_ || stream_ != stream || mine < oldest_) return;
				if (n > 0) {
					if (mine != fetches_) older_took_ = Clock::now();
					at += (uint64_t)n;
					sent_ = std::max(sent_, at);
				}
				got_ = std::max(got_, at - std::min<uint64_t>(at, connection.unconfirmed()));
			}
			if (n > 0) {
				done += (size_t)n;
				changed_.notify_all();
			}
		}
	}
}

// Asks the player once a second where it is at, and notices when it does not do its part.
void UpnpOutput::watch() {
	while (!stop_) {
		uint64_t stream = 0;
		bool tell_now = false;
		{
			std::unique_lock lock(mutex_);
			// Until it is time to ask again, whatever happens here meanwhile. (The first version
			// woke at everything that moved, and so asked the player many times a second.)
			while (!stop_ && Clock::now() < next_ask_) changed_.wait_until(lock, next_ask_);
			if (stop_) return;
			const Clock::time_point now = Clock::now();
			const bool soon = live_ && told_ && !place_.counting() && seconds_between(began_, now) < kAskSoonFor;
			next_ask_ = now + std::chrono::milliseconds(soon ? kAskSoon : kAskEvery);
			if (!open_ || !live_ || failed_) continue;
			if (!told_) {
				// A stream the player has not been told of: when it is time, and nobody else is at it.
				if (announcing_ || now < announce_at_) {
					next_ask_ = std::min(next_ask_, std::max(announce_at_, now + std::chrono::milliseconds(50)));
					continue;
				}
				announcing_ = true;
				tell_now = true;
			}
			stream = stream_;
		}
		if (tell_now) {
			std::string why;
			if (!announce(&why)) {
				std::lock_guard lock(mutex_);
				fail(why);
			}
			continue;
		}
		const UpnpPlayer& player = player_;
		const Clock::time_point asked_from = Clock::now();
		const UpnpAnswer info = tell("GetTransportInfo", {{"InstanceID", "0"}}, 2000);
		const UpnpAnswer place = info.ok ? tell("GetPositionInfo", {{"InstanceID", "0"}}, 2000) : UpnpAnswer{};
		std::lock_guard lock(mutex_);
		if (stream != stream_ || !live_ || !told_) continue;
		const Clock::time_point now = Clock::now();
		// A player that is slow to answer is busy: it is left alone as long as the answers took
		// before it is asked again. (An AV receiver took 0.5 to 1 second an answer while it
		// filled its buffer, and 5 to 15 milliseconds afterwards.)
		next_ask_ = std::max(next_ask_, now + std::chrono::milliseconds((int)(1000 * seconds_between(asked_from, now))));
		if (info.ok) {
			state_ = info.value("CurrentTransportState");
			answered_ = now;
			// What it says about where it is, if it speaks of this stream (player_place.h).
			const std::string of = place.ok ? place.value("TrackURI") : std::string();
			const bool of_this = of.find(name_) != std::string::npos;
			place_.said(seconds_now(), state_, place.ok ? upnp_seconds(place.value("RelTime")) : -1.0, of.empty() || of_this);
			// It named this stream as what it plays, and names something else now.
			ours_ = ours_ || of_this;
			if (!ours_ || of.empty() || of_this) other_since_ = now;
		}
		if (over_ && state_ == "PAUSED_PLAYBACK") over_now();      // paused at the player itself: what is left waits with it
		const bool idle = state_ == "STOPPED" || state_ == "NO_MEDIA_PRESENT";
		// What is done at the player's own remote holds here too: paused there, and set going again (also
		// after a pause from here, once it has been seen at rest: one that cannot pause plays on). What
		// it says in the moment after an order from here may be about before.
		if (info.ok) {
			const bool settled = seconds_between(ordered_at_, now) > 2.0;
			if (paused_ && (idle || state_ == "PAUSED_PLAYBACK")) rested_ = true;
			if (settled && !paused_ && state_ == "PAUSED_PLAYBACK" && place_.counting()) done_there(true);
			else if (settled && paused_ && rested_ && state_ == "PLAYING" && other_since_ == now) done_there(false);
		}
		if (place_.playing()) reached_ = std::max(reached_, heard_seconds());
		if (info.ok && !idle && !state_.empty()) {
			went_ = true;
			went_at_ = now;
			stopped_within_ = -1;
			in_hand_ = std::max(0.0, in_seconds(got_) - heard_seconds());
			usual_ = looks_ > 0 ? hands_ / looks_ : 0.0;           // (this look not among them)
			if (place_.playing() && place_.counting()) {
				hands_ += in_hand_;
				++looks_;
			}
		} else if (idle && stopped_within_ < 0) {
			stopped_within_ = went_ ? seconds_between(went_at_, now) : 0.0;
		}
		// It plays such a stream: its own count of the time says so. Our clock is no witness, since it
		// runs as well for one that says "playing" and plays nothing; of a player that gives no time,
		// that it goes on so for much longer, and goes on taking music, is.
		const bool plays = place_.counted() > 5.0 || reached_ * 1000 > options_.timeless_ms;
		if (plays && !plays_well()) well_.push_back(what_goes_out());
		went_on_ = went_on_ || place_.counted() > 0;
		if (Talk::log().on())
			Talk::log().line("  the place: %.2f s heard; fetched %.2f s, written %.2f s; in hand %.2f s, mostly %.2f s", heard_seconds(), fetched_seconds(), (double)in_stream_ / std::max(1.0, bytes_per_second()), in_hand_, usual_);
		// It answers nothing any more: gone (switched off, off the network, or its network part has stopped).
		if (!info.ok && seconds_between(answered_, now) * 1000 > options_.gone_ms) {
			fail(player.name + " does not answer any more. If it does not come back by itself, switch it off and on: its network part may have stopped");
			continue;
		}
		const bool dsd = fmt_.kind == SampleKind::DSD;
		// A form of DSD stream it has played for a while is the one for it from now on.
		if (dsd && plays) proven_ = form_;
		// DSD it says it takes, and does not: the other form at the next try, and PCM when there
		// is none left. (Opened again, `dsd_forms` says what is left; the player loop does the rest.)
		const auto not_this_dsd = [&](const std::string& what) {
			not_played_.emplace_back(form_, fmt_.rate);
			retry_ = true;
			fail(what);
		};
		// Told to fetch a DSD stream, and never came: it does not take the form. (Sooner, if it
		// has come for other streams: then no firewall keeps it out.)
		if (dsd && !came_ && !paused_ && seconds_between(began_, now) * 1000 > (ever_came_ ? options_.patience_ms / 2 : options_.patience_ms)) {
			not_this_dsd(player.name + " did not come for what it was told to fetch (" + what_goes_out() + ")");
			continue;
		}
		// Told to fetch the stream, and never came: most often a firewall on this computer.
		if (!came_ && !paused_ && seconds_between(began_, now) * 1000 > options_.patience_ms) {
			fail(player.name + " was told to fetch the music from this computer and has not come for it. A firewall on this computer is the usual reason: it must let the player in at port " +
			     std::to_string(door_->port()) + " (with ufw: sudo ufw allow from " + network_of(own_address_) + " to any port " + std::to_string(door_->port()) + ")");
			continue;
		}
		// Came, has as much as it is given ahead or more waiting for it, and goes on filling up
		// without a first sound: it says so; or it says that it plays, gives no time above zero, and
		// takes nothing more of what waits for it. (One that plays takes music all the time: at the
		// pace it is given here it never has half a minute of it in hand.)
		const double here = (double)in_stream_ / std::max(1.0, bytes_per_second());
		const bool enough = fetched_seconds() >= kLead || here - fetched_seconds() > 0.5 || ending_;
		const bool loads = state_ == "TRANSITIONING" && enough && !place_.counting();
		const bool stuck = state_ == "PLAYING" && place_.counted() <= 0 && sent_ == sent_seen_ && log_from_ + log_.size() > sent_;
		sent_seen_ = sent_;
		if (!came_ || paused_ || !(loads || stuck)) {
			filling_since_ = now;
		} else if (seconds_between(filling_since_, now) * 1000 > options_.filling_ms) {
			char seconds[32];
			std::snprintf(seconds, sizeof seconds, "%g seconds", options_.filling_ms / 1000.0);
			fail(player.name + " has been filling up for " + seconds + " and does not begin to play what it was sent (" + what_goes_out() + ")");
			continue;
		}
		// Another program told it to play something else, and it does: it is left to that.
		const bool at_its_end = over_ && reached_ + kNearTheEnd >= here;
		if (!at_its_end && seconds_between(other_since_, now) > 3.0) {
			left_ = true;
			fail(player.name + " plays something else now (another program plays to it)");
			continue;
		}
		// Came, and stopped though there is more: it does not take what it is sent.
		// (At the end of what there is to play a player stops too, and rightly: then it has been
		// given all of it, which `over_` says. Before that, a stop is a giving up, also in the last
		// seconds of the last track.)
		if (!came_ || !idle || at_its_end || paused_) idle_since_ = now;
		else if (const double idle_for = seconds_between(idle_since_, now); idle_for > 1.5) {
			const std::string what = player.name + " stopped playing what it was sent (" + what_goes_out() + ")";
			// Whether it can have played all it had before it stopped; and why it had no more: none came
			// from here, or it had less and less in hand though there was more here (the network is too
			// slow for this). How much a player has in hand is its own affair (half a second, or ten),
			// so that is measured by what it mostly had.
			const bool played_up = in_hand_ <= stopped_within_ + 0.5;
			const bool none_came = played_up && short_at_ > went_at_;
			const bool ran_dry = played_up && reached_ > 0 && in_hand_ < std::min(usual_ / 2, usual_ - 0.3);
			if ((plays_well() || went_on_) && went_ && !none_came && !ran_dry) {
				// It has played such a stream for a while (or this one for some seconds, by its own count)
				// and there was music for it: it was stopped
				// there, by a person (many a pause key stops a stream that names no end) or by another
				// program that plays to it. That is somebody's wish, and a pause here: "play" goes on
				// from the place, there or here.
				done_there(true);
				there_words_ = player.name + " was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place";
			} else if (idle_for <= 4.0) {
				// (not for long yet)
			} else if (plays_well() && (!went_ || none_came)) {
				// It did not begin what it is known to play, or ran out of it: the same again.
				retry_ = true;
				fail(what);
			} else if (dsd) {
				not_this_dsd(what);
			} else if (plainer_ < most_plain() && options_.send_as != "l16") {
				++plainer_;
				retry_ = true;                         // opened again, it is sent something plainer
				fail(what);
			} else {
				fail(what + ". It may not take any audio sent this way");
			}
		}
		changed_.notify_all();
	}
}

}  // namespace arietta
