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
#include "engine/signal_path.h"

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kAhead = 2.0;                 // seconds of audio kept ready for the player beyond what it has fetched
constexpr double kHeldAtMost = 25;          // ... and at most so many more while it takes nothing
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
// ... and not before it has had so long to begin what it was told last: until then it is not even stopped. (An AV receiver told
// to stop within a second of "play", before its first sound, said "loading" of the next song for ever, one time in four or so,
// however long that one was waited with; stopped after the first sound, never.)
constexpr double kBegins = 2.5;
// How long the connections of a song a player was taken away from wait at most, and how many songs' do.
constexpr int kEndedWaits = 20000;
constexpr size_t kEndedAtMost = 4;
// The silence behind the music in a stream that has said how long it is goes on for so long at the most: by then
// the player has played the last of the music, or never will.
constexpr double kMostSilence = 120;
// How much later than it says that it plays the sound of a player that gives no time may begin, in seconds (an AV
// receiver took 3.9, a game console 3.6).
constexpr double kBeginsLate = 5.0;
// The last moment of a track is held back until the player has been told of the next one, in seconds: some look for that
// just when they have fetched all of a track (GStreamer's "about to finish"), and what comes later is too late for them.
constexpr double kTail = 0.5;
// What a player is given every two seconds during a pause, in bytes, so that it does not take the connection for broken.
constexpr uint64_t kTrickle = 512;
// A track that turns out longer or shorter than it said by no more than this goes over into the next one's address,
// or has the first of that in its own: nothing is lost by it and nothing heard. More only where the player goes on by itself.
constexpr double kOffBy = 0.025, kOffByAhead = 1.0;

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
		char text[4096];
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

// The header of a WAV file. `audio`: how many bytes of it follow; 0xFFFFFFFF: its end is not known yet, and the
// lengths say "as long as it goes".
std::vector<uint8_t> wav_header(unsigned channels, uint32_t rate, unsigned bits, uint32_t audio) {
	std::vector<uint8_t> h;
	const unsigned frame = channels * bits / 8;
	h.insert(h.end(), {'R', 'I', 'F', 'F'});
	put_le(h, audio == 0xFFFFFFFFu ? audio : audio + 36, 4);
	h.insert(h.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
	put_le(h, 16, 4);
	put_le(h, 1, 2);                           // whole-number samples
	put_le(h, channels, 2);
	put_le(h, rate, 4);
	put_le(h, rate * frame, 4);
	put_le(h, frame, 2);
	put_le(h, bits, 2);
	h.insert(h.end(), {'d', 'a', 't', 'a'});
	put_le(h, audio, 4);
	return h;
}

constexpr size_t kWavHead = 44;
// A stream that has a length says so many bytes at the most: below 2 GiB, which every player can count to.
constexpr uint64_t kSized = 0x7FFFFFFFu;

std::string rate_words(uint32_t rate) {
	char text[32];
	if (rate % 1000 == 0) std::snprintf(text, sizeof text, "%u kHz", rate / 1000);
	else std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
	return text;
}

// "3:22:53.000", as a description gives a length.
std::string time_words(double seconds) {
	char text[40];
	const long whole = (long)seconds;
	std::snprintf(text, sizeof text, "%ld:%02ld:%02ld.%03d", whole / 3600, whole / 60 % 60, whole % 60, (int)((seconds - (double)whole) * 1000));
	return text;
}

// The stretch of a file that is asked for: "Range: bytes=0-", "bytes=0-1", "bytes=-128" (the last so many).
struct Stretch {
	bool asked = false;            // it says one
	bool from_the_end = false;
	uint64_t from = 0;             // (of the end: how many)
	uint64_t last = UINT64_MAX;    // the last byte of it; UINT64_MAX: to the end
};

Stretch stretch_asked(const HttpRequest& request) {
	Stretch s;
	const auto said = request.headers.find("range");
	if (said == request.headers.end() || said->second.compare(0, 6, "bytes=") != 0) return s;
	const char* at = said->second.c_str() + 6;
	while (*at == ' ') ++at;
	s.from_the_end = *at == '-';
	if (s.from_the_end) ++at;
	if (*at < '0' || *at > '9') return {};
	char* end = nullptr;
	s.from = std::strtoull(at, &end, 10);
	if (!s.from_the_end) {
		if (*end != '-') return {};
		if (end[1] >= '0' && end[1] <= '9') s.last = std::strtoull(end + 1, nullptr, 10);
		if (s.last < s.from) return {};
	}
	s.asked = true;
	return s;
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

UpnpOutput::UpnpOutput(Options options) : options_(std::move(options)), player_(options_.player), asked_what_it_takes_(!options_.player.takes.empty()) {
	if (!options_.memory) return;
	const PlayerLearnt before = options_.memory->get();
	for (const SendWay way : {SendWay::Wav, SendWay::OtherName, SendWay::Endless, SendWay::Bare})
		if (before.way == send_way_name(way) && (way != SendWay::Bare || options_.bare_too)) way_ = way;
	limit_ = std::clamp(before.limit, 0, 2);
	surely_ = before.plays;
	next_ = before.next;
	as_file_ = before.file;
	over_way_ = before.over;
	for (const std::string& form : before.no_dsd)
		if (const size_t space = form.find(' '); space != std::string::npos) not_played_.emplace_back(form.substr(0, space), (uint32_t)std::strtoul(form.c_str() + space, nullptr, 10));
}

void UpnpOutput::remember() {
	if (!options_.memory) return;
	PlayerLearnt now;
	if (way_) now.way = send_way_name(*way_);
	now.limit = limit_;
	now.next = next_;
	now.file = as_file_;
	now.over = over_way_;
	// (The last dozen: a player is sent a few kinds, not all there are.)
	now.plays.assign(surely_.end() - (ptrdiff_t)std::min<size_t>(surely_.size(), 12), surely_.end());
	for (const auto& [form, rate] : not_played_) now.no_dsd.push_back(form + " " + std::to_string(rate));
	options_.memory->set(std::move(now));
}

UpnpOutput::~UpnpOutput() {
	close();
	stop_ = true;
	changed_.notify_all();
	// No more answers at the door (this waits for those that are being given to end, which they
	// do when they see `stop_`), and the door itself is closed if nobody else answers there.
	at_the_door_.reset();
	pictures_at_the_door_.reset();
	door_.reset();
	if (watcher_.joinable()) watcher_.join();
}

std::string UpnpOutput::by() const { return options_.by.empty() ? std::string() : " by " + options_.by; }
const char* send_way_name(SendWay way) {
	switch (way) {
		case SendWay::OtherName: return "other name";
		case SendWay::Endless: return "endless";
		case SendWay::Bare: return "bare";
		default: return "wav";
	}
}

namespace {

// The names a WAV goes by. The first is the usual one, and what players that list another take as well, mostly.
const char* const kWavKinds[] = {"audio/wav", "audio/x-wav", "audio/wave", "audio/vnd.wave"};

// The one the player lists; nullptr: none of them.
const char* listed_wav(const UpnpPlayer& player) {
	for (const char* kind : kWavKinds)
		if (player.takes_kind(kind)) return kind;
	return nullptr;
}

}  // namespace

std::vector<SendWay> UpnpOutput::ways() const {
	if (options_.send_as == "l16") return {SendWay::Bare};
	std::vector<SendWay> ways = {SendWay::Wav};
	const bool lists_wav = listed_wav(player_) != nullptr;
	// (What a Cast device is told about a WAV's name makes no difference to it.)
	if (!lists_wav && !options_.talk) ways.push_back(SendWay::OtherName);
	ways.push_back(SendWay::Endless);
	if (!options_.bare_too) return ways;
	const bool lists_bare = std::any_of(player_.takes.begin(), player_.takes.end(), [](const std::string& kind) { return kind.compare(0, 9, "audio/l16") == 0; });
	ways.insert(!lists_wav && lists_bare ? ways.begin() : ways.end(), SendWay::Bare);
	return ways;
}
SendWay UpnpOutput::way() const { return options_.send_as == "l16" ? SendWay::Bare : way_ ? *way_ : ways().front(); }
bool UpnpOutput::bare() const { return sending_ == SendWay::Bare; }
bool UpnpOutput::sized() const { return fmt_.kind == SampleKind::PCM && sending_ != SendWay::Endless; }
uint64_t UpnpOutput::said_bytes() const {
	if (sized()) return (bare() ? 0 : kWavHead) + (kSized - 36 - kWavHead) / wire_frame_ * wire_frame_;
	return kWavHead + 0xFFFFFFFFull;
}
std::string UpnpOutput::wav_name() const {
	if (sending_ == SendWay::OtherName) return kWavKinds[1];
	const char* listed = listed_wav(player_);
	return listed ? listed : kWavKinds[0];
}
std::string UpnpOutput::dlna(bool ranges) const {
	// No ranges beyond what is kept (OP=00; 01 for a player that is told to jump by itself, take_place()), not converted from something else that is there too (CI=0), sent as it is
	// played, and the connection may be left waiting (the flags: streaming, background, stalling, DLNA 1.5).
	return std::string(fmt_.kind == SampleKind::PCM && bare() ? "DLNA.ORG_PN=LPCM;" : "") + (ranges ? "DLNA.ORG_OP=01;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000" : "DLNA.ORG_OP=00;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000");
}
uint32_t UpnpOutput::top_rate() const { return std::min<uint32_t>(way() == SendWay::Bare || limit_ >= 2 ? 48000 : limit_ == 1 ? 96000 : 768000, options_.highest_rate); }
unsigned UpnpOutput::top_bits() const { return way() == SendWay::Bare || limit_ >= 2 ? 16 : options_.most_bits; }

bool UpnpOutput::next_form() {
	if (fmt_.kind == SampleKind::DSD) return false;
	if (tried_.empty()) {
		first_way_ = way_;
		first_limit_ = limit_;
	}
	const std::string sent = what_goes_out();
	if (std::find(tried_.begin(), tried_.end(), sent) == tried_.end()) tried_.push_back(sent);
	if (std::find(tried_ways_.begin(), tried_ways_.end(), sending_) == tried_ways_.end()) tried_ways_.push_back(sending_);
	// Less of the same first: what most players lack is a high rate, or 24 bits.
	const int limit = limit_;
	while (limit_ < 2) {
		++limit_;
		if (fmt_.rate > top_rate() || wire_bits_ > top_bits()) return true;
	}
	limit_ = limit;
	// Then the forms that were not tried yet, in their order.
	for (const SendWay next : ways()) {
		if (std::find(tried_ways_.begin(), tried_ways_.end(), next) != tried_ways_.end()) continue;
		way_ = next;
		return true;
	}
	// None is left. Where one of them was given up because it stood still, the player may only have been slow to
	// begin: the first of them once more, and it is waited for longer.
	if (stood_ && !patient_) {
		patient_ = true;
		way_ = tried_ways_.front();
		return true;
	}
	return false;
}

std::string UpnpOutput::all_tried() const {
	std::string all;
	for (const std::string& sent : tried_) all += (all.empty() ? "" : "; ") + sent;
	return ". It played none of what it was sent (" + all + "). It may show the reason on its own screen; what it is sent at the most is a choice under Settings, Output (\"Sent at most\")";
}

void UpnpOutput::not_this(const std::string& what) {
	const bool known = plays_well();
	std::string words = what;
	// A moment of it at the most was heard: the next form begins where this one did. (Heard twice is better than lost.)
	if (place_.counted() <= 0) place_.stopped_at(seconds_now(), 0);
	if (fmt_.kind == SampleKind::DSD) {
		// DSD it says it takes, and does not: the other form at the next try, and PCM when there is none left. (Opened
		// again, `dsd_forms` says what is left; the player loop does the rest.)
		not_played_.emplace_back(form_, fmt_.rate);
		retry_ = true;
	} else if (plays_surely()) {
		// It has surely played such a stream before: it is not for what it is. The same again.
		retry_ = true;
	} else if (next_form()) {
		retry_ = another_ = true;
	} else {
		words += all_tried();
		nothing_played();
	}
	// (Each form is tried once, so that comes to an end by itself. One that had played for a while before it failed
	// could go on so for ever, from one form to the other: that is counted by the player loop, as any failure is.)
	another_ = another_ && !known;
	fail(words);
}

void UpnpOutput::nothing_played() {
	way_ = first_way_;
	limit_ = first_limit_;
	patient_ = stood_ = false;
	tried_.clear();
	tried_ways_.clear();
}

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
	return wav_name();
}

std::string UpnpOutput::ending() const { return fmt_.kind == SampleKind::DSD ? "." + form_ : bare() ? ".pcm" : ".wav"; }

std::vector<uint8_t> UpnpOutput::beginning(uint64_t audio) const {
	if (fmt_.kind == SampleKind::DSD) return form_ == "dsf" ? dsf_stream_header(fmt_.channels, fmt_.rate, audio) : dsdiff_stream_header(fmt_.channels, fmt_.rate, audio);
	return bare() ? std::vector<uint8_t>() : wav_header(fmt_.channels, fmt_.rate, wire_bits_, audio > 0 ? (uint32_t)audio : 0xFFFFFFFFu);
}

size_t UpnpOutput::wire_unit() const {
	if (fmt_.kind == SampleKind::DSD) return form_ == "dsf" ? DsfBlocks::kBlock * fmt_.channels : fmt_.channels;
	return wire_frame_;
}

double UpnpOutput::frames_per_second() const { return fmt_.kind == SampleKind::DSD ? fmt_.rate / 8.0 : (double)fmt_.rate; }

std::string UpnpOutput::what_goes_out() const {
	if (fmt_.kind == SampleKind::DSD) return dsd_name(fmt_.rate) + " as a " + (form_ == "dsf" ? "DSF" : "DSDIFF") + " stream";
	return (bare() ? "bare samples" : sending_ == SendWay::Endless ? "WAV without a length" : sending_ == SendWay::OtherName ? "WAV as " + wav_name() : std::string("WAV")) + ", " + rate_words(fmt_.rate) + ", " + std::to_string(wire_bits_) + " bits";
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

// Which kinds of audio the player says it takes: asked until it has said so when DSD is to go to it, and once for
// the name a WAV has there.
void UpnpOutput::learn_what_it_takes(bool once) {
	{
		std::lock_guard lock(mutex_);
		if (asked_what_it_takes_ || player_.description.empty() || (once && asked_once_)) return;
		asked_once_ = true;
	}
	UpnpPlayer asked;
	bool answered = false;
	{
		std::lock_guard one(talk_);
		// Once more where it says nothing: a question can get lost.
		for (int i = 0; i < 2 && !answered && !net::given_up(); ++i)
			answered = upnp_describe(player_.description, asked, nullptr, true) && asked.said_what_it_takes;
	}
	std::lock_guard lock(mutex_);
	// Without an answer (it was slow, or the asking was given up: net::GiveUp) it has not said that it
	// takes no DSD: it is asked again the next time.
	if (!answered) return;
	asked_what_it_takes_ = true;
	player_.takes = asked.takes;
	if (Talk::log().on()) {
		std::string kinds;
		for (const std::string& kind : player_.takes) kinds += (kinds.empty() ? "" : ", ") + kind;
		Talk::log().line("%s (%s, %s) says it takes: %s", player_.name.c_str(), player_.maker.c_str(), player_.model.c_str(), kinds.c_str());
	}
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
	silent_ = !answer.ok && answer.status == 0;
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
void UpnpOutput::stop_player(bool goes_on) {
	// Seen through as a whole, whoever gives up waiting for the output (net::GiveUp): the wait is
	// part of the order. Told what to play next while it is still stopping, a receiver hung once.
	static const std::atomic<bool> never{false};
	const net::GiveUp seen_through(never);
	// One that says nothing to it (switched off, or its network part hangs) is not asked on: whoever
	// chooses another output, or quits, waits here. One that said nothing to the question before either
	// has a moment.
	const UpnpAnswer said = tell("Stop", {{"InstanceID", "0"}}, silent_ && !goes_on ? 500 : 3000);
	if (!goes_on && !said.ok && said.status == 0) return;
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(2500);
	while (Clock::now() < until && !stop_) {
		const std::string state = state_now(1500);
		if (state.empty() || state == "STOPPED" || state == "NO_MEDIA_PRESENT") break;
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	// One that reads files may say so before its reader has let go: that a moment, too.
	std::unique_lock lock(mutex_);
	if (as_file_) changed_.wait_for(lock, std::chrono::milliseconds(1500), [&] { return readers_ == 0 || stop_; });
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
	// (Nothing that can be heard lies above the 40 kHz that 88.2 kHz holds of a DSD file but the noise of DSD itself.)
	caps.most_from_dsd = options_.most_from_dsd;
	for (const uint32_t rate : caps.rates)
		if (rate > caps.most_from_dsd && std::any_of(surely_.begin(), surely_.end(), [&](const std::string& kind) { return kind.find(", " + rate_words(rate) + ", ") != std::string::npos; })) caps.most_from_dsd = rate;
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
	// It is tried again from the last place it gave (or "play" goes on there), and what can have been heard since
	// between two answers: not from where our own clock has got to, which runs on while the player says that it plays.
	const double now = seconds_now(), confirmed = place_.confirmed();
	place_.pause(now, true);
	if (confirmed > 0) place_.stopped_at(now, place_.at(now, confirmed + kAskEvery / 1000.0 * 1.5));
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
		// What it is sent is named as the player lists it.
		if (options_.send_as != "l16") learn_what_it_takes(true);
		std::lock_guard lock(mutex_);
		if (fmt.rate > top_rate()) return no("the rate is above what is sent to this network player");
	}
	// Whether it can be told of a track before the one it plays is over.
	if (!offers_next_ && options_.tracks != "one") {
		std::optional<bool> offers = options_.talk && options_.talk->offers("SetNextAVTransportURI");
		if (!options_.talk) {
			std::lock_guard one(talk_);
			offers = upnp_offers(player_, "SetNextAVTransportURI");
		}
		std::lock_guard lock(mutex_);
		offers_next_ = offers.value_or(false);
		Talk::log().line("it %s", *offers_next_ ? "can be told of the next track ahead" : !offers ? "does not say whether it can be told of the next track ahead" : "cannot be told of the next track ahead");
	}
	if (as_file_ && options_.talk && options_.talk->offers("Seek")) offers_seek_ = offers_seek_.value_or(true);
	if (as_file_ && !options_.talk && !offers_seek_) {
		std::lock_guard one(talk_);
		const bool jumps = upnp_offers(player_, "Seek").value_or(false);
		std::lock_guard lock(mutex_);
		offers_seek_ = jumps;
	}
	// The port the player comes to. The one that was asked for, so that a firewall can be told
	// about it once; any other if that one is taken (a second Arietta playing to a player).
	if (!door_) {
		std::string why;
		door_ = LanDoor::open(options_.port, options_.only_here, &why);
		if (!door_) door_ = LanDoor::open(0, options_.only_here, &why);
		if (!door_) return no(why);
		at_the_door_ = door_->answer("/stream/", [this](net::Stream& connection, const HttpRequest& request) { answer(connection, request); });
		pictures_at_the_door_ = door_->answer("/art/", [this](net::Stream& connection, const HttpRequest& request) { answer_picture(connection, request); });
		watcher_ = std::thread([this] { watch(); });
	}
	// In its form; and if the player refuses that, in the next, as long as this audio can go out that way.
	bool asked_again = false;
	// A no without a look at the stream says nothing of the audio where its words are that it found nothing, or is
	// not ready: its program for this may only be starting (a game console: "Resource not found", at once, and 40
	// seconds later it took the same). The same is offered again a few times; and if it says no to everything else
	// as well, what it is sent the next time is what it would have been sent before.
	int waited = 0;
	bool came = false;
	std::string first_why;
	const std::optional<SendWay> way_before = way_;
	const int limit_before = limit_;
	const auto nothing_found = [](int code) { return code == 701 || code == 702 || code == 705 || code == 715 || code == 716; };
	for (;;) {
	{
		std::lock_guard lock(mutex_);
		fmt_ = fmt;
		retry_ = another_ = same_again_ = false;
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
			sending_ = way();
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
	bool again = false, wait = false;
	{
		std::lock_guard lock(mutex_);
		came = came || came_;
		if (refused_ && !came_ && nothing_found(refused_code_) && waited < 3) {
			again = wait = true;
			++waited;
			if (first_why.empty()) first_why = why;
		} else if (refused_ && plays_well()) {
			// It has played such a stream before: the no is not about the audio (it is busy with
			// something). Once more the same.
			again = !asked_again;
			asked_again = true;
		} else if (dsd && refused_) {
			// It says it takes DSD and said no to this: the other form, if there is one.
			not_played_.emplace_back(form_, fmt.rate);
			again = !dsd_forms(fmt.rate).empty();
		} else if (!dsd && refused_ && next_form()) {
			again = fmt.rate <= top_rate();
			if (!again) why += std::string("; at the next try it is sent nothing above ") + (limit_ == 1 && way() != SendWay::Bare ? "96 kHz" : "48 kHz and 16 bits");
		} else if (!dsd && refused_) {
			if (tried_.size() > 1) why += all_tried();
			nothing_played();
		}
	}
	if (wait) {
		Talk::log().line("no, and it has not come for it: the same once more in %d ms", waited * options_.wakes_ms);
		const Clock::time_point until = Clock::now() + std::chrono::milliseconds(waited * options_.wakes_ms);
		while (Clock::now() < until && !net::given_up() && !stop_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (net::given_up() || stop_) return no(why);
	}
	if (!again) {
		if (waited > 0 && !came) {
			std::lock_guard lock(mutex_);
			nothing_played();
			way_ = way_before;
			limit_ = limit_before;
			return no(first_why + ". It has not looked at it either: it may be busy, or still be starting its program for this. \"Play\" tries again");
		}
		return no(why);
	}
	}
}

bool UpnpOutput::can_retry() const {
	std::lock_guard lock(mutex_);
	return retry_;
}

bool UpnpOutput::another_form() const {
	std::lock_guard lock(mutex_);
	return retry_ && another_;
}

bool UpnpOutput::same_again() const {
	std::lock_guard lock(mutex_);
	return retry_ && same_again_;
}

std::string UpnpOutput::moved() const {
	std::lock_guard lock(mutex_);
	return moved_;
}

// (Paused at its own remote within the first moments, a player keeps its connection; one that gave the stream up after a
// split second of it lets go.)
bool UpnpOutput::got_on() const { return place_.counted() > 0 || heard_seconds() - from_ >= 3.0 || (place_.confirmed() > 0 && fetching_ > 0); }

bool UpnpOutput::plays_well() const { return std::find(well_.begin(), well_.end(), what_goes_out()) != well_.end(); }

bool UpnpOutput::plays_surely() const { return std::find(surely_.begin(), surely_.end(), what_goes_out()) != surely_.end(); }

Output::Tracks UpnpOutput::tracks() const {
	std::lock_guard lock(mutex_);
	if (options_.tracks == "one" || (open_ ? sending_ : way()) == SendWay::Endless) return Tracks::InOneStream;
	return options_.tracks != "joined" || next_ == "ahead" ? Tracks::ByThemselves : Tracks::UnlessTheyRunOn;
}

void UpnpOutput::comes_next(uint64_t at, const Coming& c) {
	Coming coming = c;
	// (Outside the lock: whoever knows may have to look into the library for it.)
	if (options_.tracks != "one" && options_.picture) coming.picture = options_.picture(coming);
	std::lock_guard lock(mutex_);
	if (!open_) {
		borders_.clear();
		about_ = coming;
	} else {
		borders_.emplace_back(at, coming);
	}
}

bool UpnpOutput::takes_next() const { return options_.tracks != "one" && offers_next_.value_or(false) && next_ != "no"; }

// `start`: where it begins in the stream; `written_to`: where the first of its own audio is, which may lie a little
// before that or behind it (kOffBy).
UpnpOutput::Part UpnpOutput::make_part(const Coming* about, uint64_t start, uint64_t written_to) const {
	Part p;
	p.name = a_name();
	p.start = p.from = start;
	p.zero = in_seconds(start);
	if (about) p.about = *about, p.base = about->from;
	if (about && options_.tracks != "one" && sending_ != SendWay::Endless && !about->live && about->seconds > 0 && about->run_seconds >= 0) {
		double seconds = std::max(about->seconds, about->run_seconds);
		if (about->guessed) seconds = seconds * 1.03 + 5;      // (rather a little silence at its end than its end left out)
		const uint64_t unit = wire_unit(), own = (uint64_t)std::llround(seconds * frames_per_second()) * wire_frame_;
		const uint64_t audio = written_to + own > start ? (written_to + own - start + unit - 1) / unit * unit : unit;
		p.song = fmt_.kind == SampleKind::DSD || audio + kWavHead <= std::min(said_bytes(), options_.longest_wav);
		if (p.song) p.said = audio;
	}
	if (!p.song && sized()) p.said = said_bytes() - (bare() ? 0 : kWavHead);
	p.head = beginning(p.said);
	return p;
}

void UpnpOutput::next_part(const Coming& about) {
	if (options_.tracks == "one" || sending_ == SendWay::Endless) return;
	Part& last = parts_.back();
	const double per_second = frames_per_second() * (double)wire_frame_;
	const uint64_t here = log_from_ + log_.size() + blocks_.held(), promised = last.start + last.said;
	// Its music runs on from the one before, and that is known to: they go together.
	if (about.follows_on && (!last.song || (last.about.run_seconds > 0 && (double)here + about.seconds * per_second <= (double)promised + per_second))) return;
	const bool ahead = takes_next();
	const double off = ((double)here - (double)promised) / per_second;
	if (last.song && (off >= 0 || -off <= (ahead ? kOffByAhead : kOffBy))) {
		last.end = promised;
		parts_.push_back(make_part(&about, promised, here));
		parts_.back().by_order = !ahead;
	} else {
		// It ends before what it said (or said nothing that means its end): silence, until the player is told of the next one.
		if (fmt_.kind == SampleKind::DSD && form_ == "dsf") blocks_.finish(log_);
		Part& before = parts_.back();
		before.end = log_from_ + log_.size();
		const uint64_t start = before.end;
		parts_.push_back(make_part(&about, start, start));
		parts_.back().by_order = true;
	}
	const Part& next = parts_.back();
	Talk::log().line("the next track begins at %.2f s of the stream: %s%s; the player is told of it %s", in_seconds(next.start), next.name.c_str(), ending().c_str(), next.by_order ? "when this one is over" : "now");
	if (!next.by_order && told_) next_ask_ = std::min(next_ask_, Clock::now());
	changed_.notify_all();
}

std::string UpnpOutput::address_of(const Part& part) const { return "http://" + own_address_ + ":" + std::to_string(door_->port()) + "/stream/" + part.name + ending(); }

std::string UpnpOutput::description_of(Part& part) {
	const Coming& about = part.about;
	const bool named = options_.tracks != "one" && !about.title.empty();
	std::string title = named ? about.title : "Arietta";
	UpnpSong song;
	if (named) {
		// Several in one: by their names, or as the album they are of.
		if (about.run_seconds != 0) {
			if (part.song && about.run_titles.size() <= 3) {
				title.clear();
				for (const std::string& one : about.run_titles) title += (title.empty() ? "" : " / ") + one;
			} else if (!about.album.empty()) {
				title = about.album;
			}
		}
		song.artist = about.artist;
		song.album = about.album;
		song.live = about.live;
		if (part.picture.empty() && !about.picture.empty()) {
			// (The same picture keeps its address: a player need not fetch it for each track.)
			const auto known = std::find_if(pictures_.begin(), pictures_.end(), [&](const auto& p) { return p.second == about.picture; });
			if (known != pictures_.end()) {
				part.picture = known->first;
			} else {
				part.picture = a_name();
				pictures_.emplace_back(part.picture, about.picture);
				if (pictures_.size() > 16) pictures_.erase(pictures_.begin());
			}
		}
		if (!part.picture.empty()) song.picture = "http://" + own_address_ + ":" + std::to_string(door_->port()) + "/art/" + part.picture + ".jpg";
	}
	part.ranged = as_file_ && offers_seek_.value_or(false) && part.song && sized() && !bare() && !about.guessed && !about.live && about.run_seconds == 0;
	const bool dsd = fmt_.kind == SampleKind::DSD;
	const double seconds = part.song ? std::max(about.seconds, about.run_seconds) : part.said ? in_seconds(part.said) : 0.0;
	const UpnpAudio audio{fmt_.rate, wire_bits_, fmt_.channels, dlna(part.ranged), part.said ? part.head.size() + part.said : 0, seconds > 0 && !about.live ? time_words(seconds) : std::string()};
	return upnp_item(address_of(part), kind(), title, dsd && !part.song ? nullptr : &audio, named ? &song : nullptr);
}

// The player is told of the next track while it plays the one before. True: it was asked something just now.
bool UpnpOutput::offer_next() {
	std::string address, described;
	uint64_t stream = 0;
	size_t which = 0;
	{
		std::lock_guard lock(mutex_);
		which = at_ + 1;
		if (!open_ || !live_ || !told_ || paused_ || announcing_ || failed_ || which >= parts_.size()) return false;
		Part& next = parts_[which];
		if (next.offered || next.by_order) return false;
		// (Some say no to it while they are not playing; but if time is short it is tried all the same. Not while it still fills up
		// for this one, though, however short that is.)
		if (state_ != "PLAYING" && heard_seconds() <= std::max(in_seconds(parts_[at_].start), in_seconds(next.start) - 4.0)) return false;
		stream = stream_;
		address = address_of(next);
		described = description_of(next);
		offering_ = true;
	}
	const UpnpAnswer said = tell("SetNextAVTransportURI", {{"InstanceID", "0"}, {"NextURI", address}, {"NextURIMetaData", described}}, 5000);
	std::lock_guard lock(mutex_);
	offering_ = false;
	changed_.notify_all();
	if (stream != stream_ || which >= parts_.size()) return true;
	if (said.ok) {
		parts_[which].offered = true;
		next_refused_ = 0;
	} else {
		// Then it is told when the time comes. (Asked again at the next border; not a third time.)
		parts_[which].by_order = true;
		if (said.status != 0 && (++next_refused_ >= 2 || said.code == 401 || said.code == 602)) {
			next_ = "no";
			remember();
		}
	}
	changed_.notify_all();
	return true;
}

void UpnpOutput::begin_looks(Clock::time_point now) {
	began_ = idle_since_ = answered_ = now;
	state_.clear();
	oldest_ = fetches_ + 1;
	fetching_ = 0;
	let_go_at_ = -1;
	beyond_ = 0;
	in_hand_ = usual_ = hands_ = 0;
	looks_ = 0;
	stopped_within_ = -1;
	went_ = false;
	went_at_ = short_at_ = Clock::time_point();
	sent_seen_ = got_ = sent_;
	confirmed_seen_ = sure_ = 0;
	moves_on_.begin_again();
	stands_.begin_again();
	rests_.begin_again();
	rests_since_.reset();
	there_since_.reset();
	error_since_.reset();
	time_ = -1;
	time_moves_ = 0;
}

bool UpnpOutput::at_border(std::unique_lock<std::mutex>& lock, bool idle, const std::string& names, double time) {
	if (at_ + 1 >= parts_.size() || paused_) {
		border_since_.reset();
		return false;
	}
	const std::string player = player_.name;
	Part& current = parts_[at_];
	Part& next = parts_[at_ + 1];
	const Clock::time_point now = Clock::now();
	const double heard = heard_seconds(), begins = in_seconds(next.start);
	const bool named = names.find(next.name) != std::string::npos;
	if (next.offered) {
		// Which of the two it plays is told by the time it gives, and not by the name alone: some name the next one as
		// soon as they have fetched all of this (GStreamer's), and some go on naming the first for ever.
		const double here = current.zero + time, there = next.zero + time;
		// (Without a time its name counts only once it has had all of this one: some fetch both at once, and name the next as soon as
		// they are told of it. What it had not had of this one was then not sent any more.)
		const bool had_all = current.sent >= std::min(current.end, next.start);
		const bool fits = time >= 0 ? std::abs(there - heard) < std::abs(here - heard) : had_all ? named || heard >= begins + 1.0 : heard >= begins + 5.0;
		// (And the count of some runs on over the border.)
		const bool runs_on = time >= 0 && !fits && here >= begins + 0.7;
		// It let go of this one for the next: whatever our clock says by the time it is asked, it has not played this to its end.
		const bool let_go = next.came && next.instead && next.came_at < begins - 0.7 && (named || idle || time < 0);
		if (next.came && !idle && !let_go && (fits || runs_on) && heard >= begins - 3.0) {
			if (runs_on) next.zero = current.zero;
			next_seen_ = next.came_at >= 0 && next.came_at < begins - 0.3 ? "ahead" : "late";
			Talk::log().line("  it has gone on to the next track, which it came for %.2f s before the end of the last", begins - next.came_at);
			++at_;
			border_since_.reset();
			went_early_ = 0;
			return false;
		}
		// It plays the next one, long before this one is over: it took it for an order to play that now.
		const bool early = let_go || (named && next.came && heard < begins - 3.0 && time >= 0 && here < heard - 3.0);
		if (early && went_early_ == 0) left_early_ = std::max(0.0, (let_go ? next.came_at : heard - time) - from_);
		went_early_ = early ? went_early_ + 1 : 0;
		if (went_early_ >= (let_go ? 1 : 2)) {
			place_.stopped_at(seconds_now(), left_early_);
			next_ = "no";
			remember();
			retry_ = another_ = true;
			fail(player + " went to the next track before this one was over; from now on it is told of each when its time has come");
			return true;
		}
		if (early) return true;
	}
	const double over = in_seconds(std::min(current.end, next.start));
	// (One that says nothing of its place: it had all of this one, and has said that it plays for as long as that is.)
	const bool played_it = place_.confirmed() <= 0 && current.sent >= std::min(current.end, next.start) && seconds_between(began_, went_at_) >= over - from_ - 1.5;
	const bool rests = idle && went_ && (reached_ + kNearTheEnd >= over || played_it);
	if (!rests && heard < over - 0.05) {
		border_since_.reset();
		// (Looked at just when it is due, so that nothing is lost by waiting for the next look.)
		if (over - heard < 1.2) next_ask_ = std::min(next_ask_, now + std::chrono::milliseconds((int)(1000 * (over - heard)) + 100));
		return false;
	}
	if (!border_since_) border_since_ = now;
	next_ask_ = std::min(next_ask_, now + std::chrono::milliseconds(kAskSoon));
	const double since = seconds_between(*border_since_, now);
	const double wait = next.by_order || !next.offered ? (rests ? 0.0 : place_.confirmed() > 0 ? 1.0 : kBeginsLate) : rests ? (next.came ? 3.0 : 1.5) : next.came ? 6.0 : 3.0;
	if (since < wait) return true;
	if (next.offered) {
		Talk::log().line("  it was told of the next track, and did not go on to it");
		next_ = "no";
		remember();
	}
	++at_;
	Part& now_at = parts_[at_];
	by_place_ = false;
	from_ = now_at.zero = in_seconds(now_at.start);
	place_.begin(seconds_now());
	begin_looks(now);
	came_ = false;
	pace_started_ = false;
	border_since_.reset();
	next_seen_.clear();
	went_early_ = 0;
	announcing_ = true;
	lock.unlock();
	std::string why;
	const bool told = announce(&why);
	lock.lock();
	if (!told) {
		retry_ = true;
		fail(why);
	}
	return true;
}

// The picture of a track, for the player's own screen.
void UpnpOutput::answer_picture(net::Stream& connection, const HttpRequest& request) {
	std::string what;
	{
		std::lock_guard lock(mutex_);
		for (const auto& [name, stands_for] : pictures_)
			if (request.target == "/art/" + name + ".jpg") what = stands_for;
	}
	std::vector<uint8_t> bytes;
	if (!what.empty() && options_.picture_bytes && (request.method == "GET" || request.method == "HEAD")) bytes = options_.picture_bytes(what);
	Talk::log().line("the player comes for a picture: %s; %zu bytes", request.method.c_str(), bytes.size());
	HttpHeaders headers = {{"Content-Length", std::to_string(bytes.size())}, {"Connection", "close"}};
	if (!bytes.empty()) {
		headers.emplace_back("Content-Type", "image/jpeg");
		headers.emplace_back("transferMode.dlna.org", "Interactive");
	}
	const std::string head = http_head(bytes.empty() ? 404 : 200, headers);
	if (connection.write_all(head.data(), head.size(), 5000) && request.method == "GET" && !bytes.empty()) connection.write_all(bytes.data(), bytes.size(), 10000);
}

// A new stream under a name of its own: what is written from now on goes into it. The mutex
// is held. The player is told about it at `tell_at` (`announce`).
void UpnpOutput::new_stream(Clock::time_point tell_at) {
	++stream_;
	log_.clear();
	blocks_.clear();
	log_from_ = 0;
	sent_ = 0;
	parts_.clear();
	at_ = 0;
	border_since_.reset();
	next_seen_.clear();
	went_early_ = 0;
	parts_.push_back(make_part(about_ ? &*about_ : nullptr, 0, 0));
	ending_ = false;
	over_ = false;
	played_all_ = false;
	came_ = false;
	in_stream_ = 0;
	before_ = written_;
	const Clock::time_point now = Clock::now();
	began_ = idle_since_ = answered_ = now;
	state_.clear();
	place_.begin(seconds_now());
	from_ = 0;
	oldest_ = fetches_ + 1;
	fetching_ = 0;
	let_go_at_ = -1;
	beyond_ = 0;
	rested_ = went_on_ = false;
	reached_ = in_hand_ = usual_ = hands_ = 0;
	looks_ = 0;
	stopped_within_ = -1;
	went_ = false;
	went_at_ = short_at_ = Clock::time_point();
	sent_seen_ = got_ = 0;
	confirmed_seen_ = sure_ = 0;
	moves_on_.begin_again();
	ours_ = left_ = false;
	old_name_.clear();
	other_since_.reset();
	pace_started_ = false;
	pace_seconds_ = 0;
	stands_.begin_again();
	time_ = -1;
	time_moves_ = 0;
	rests_.begin_again();
	rests_since_.reset();
	there_since_.reset();
	taken_.clear();
	wanted_ = 0;
	by_place_ = straight_ = false;
	if (kept_) take_place();
	live_ = true;
	told_ = false;
	announce_at_ = tell_at;
	next_ask_ = std::min(next_ask_, tell_at);
	Talk::log().line("a stream begins here: %s%s (%s); the player is to be told in %d ms", parts_[0].name.c_str(), ending().c_str(), what_goes_out().c_str(),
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
			began_ = idle_since_ = answered_ = ordered_at_ = told_at_ = now;
			not_begun_ = !paused_;
			loaded_for_.reset();
			place_.begin(seconds_now());
			if (paused_) place_.pause(seconds_now(), true);           // paused while it was being told
			next_ask_ = now + std::chrono::milliseconds(kAskSoon);
		} else {
			// (What was heard of the tracks before this one counts.)
			before_ += std::min(in_stream_, (uint64_t)(from_ * frames_per_second()) * std::max<size_t>(1, fmt_.frame_bytes()));
			in_stream_ = 0;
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
		refused_code_ = 0;
	}
	// What it is doing, and which of this computer's addresses it is reached from.
	std::string own = options_.own_address;
	UpnpAnswer asked = tell("GetTransportInfo", {{"InstanceID", "0"}}, 3000);
	if (!asked.ok) asked = tell("GetTransportInfo", {{"InstanceID", "0"}}, 3000);       // once more: a question can get lost
	if (own.empty()) own = asked.own_address;
	const std::string state = asked.ok ? asked.value("CurrentTransportState") : std::string();
	if (state.empty() || own.empty())
		return done(false, player.name + " cannot be reached (" + (asked.what.empty() ? "it answers nothing that makes sense" : asked.what) + "). If it stays that way, switch it off and on: its network part may have stopped", false);
	const bool at_rest = state == "STOPPED" || state == "NO_MEDIA_PRESENT";
	std::string to;                                // where in what it has it is to jump
	{
		std::lock_guard lock(mutex_);
		if (by_place_ && kept_ && !at_rest) to = time_words(jump_to_);
		else if (by_place_) not_by_place();
	}
	if (!to.empty()) {
		if (const size_t point = to.find('.'); point != std::string::npos) to.resize(point);       // (whole seconds: not all of them read more)
		const UpnpAnswer jumped = tell("Seek", {{"InstanceID", "0"}, {"Unit", "REL_TIME"}, {"Target", to}}, 5000);
		if (jumped.ok) {
			if (state == "PAUSED_PLAYBACK") tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}});
			{
				std::lock_guard lock(mutex_);
				own_address_ = own;
				jumped_there_ = Clock::now();
			}
			done(true, {}, false);
			bool pauses = false;
			{
				std::lock_guard lock(mutex_);
				pauses = paused_ && live_ && told_;
			}
			if (pauses) tell("Pause");
			return true;
		}
		// Then as with any other: stopped, and told of the rest under an address of its own; and not asked again.
		std::lock_guard lock(mutex_);
		offers_seek_ = false;
		Talk::log().line("it does not jump by itself; it is told of the rest of the track instead");
	}
	// One that takes files is told of the next song while it plays this one: stopped, a television leaves its player, shows its
	// other source, and comes back. One that does not go over so is stopped first from then on.
	bool straight = false;
	{
		std::lock_guard lock(mutex_);
		straight = state == "PLAYING" && kept_ && as_file_ && over_way_ != "stop";
		if (kept_) leave_open(kept_->stream, kept_->part);
	}
	if (!at_rest && !straight) stop_player(true);
	{
		std::lock_guard lock(mutex_);
		if (by_place_) not_by_place();
		kept_.reset();
		changed_.notify_all();
	}
	// Wanted no longer (net::GiveUp): then it is not told to play what would be stopped at once.
	if (net::given_up()) return done(false, player.name + " was asked no longer", false);
	std::string address, described;
	{
		std::lock_guard lock(mutex_);
		own_address_ = own;
		address = address_of(parts_[at_]);
		described = description_of(parts_[at_]);
		Talk::log().line("described as: %s", described.substr(std::min(described.size(), described.find("<res"))).c_str());
	}
	// (Some look at the stream before they answer, or start a program for it first: a game console took 3.6 s.)
	UpnpAnswer said = tell("SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", described}}, 12000);
	if (said.ok) said = tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}}, 12000);
	if (straight && !said.ok && said.status != 0) {
		{
			std::lock_guard lock(mutex_);
			over_way_ = "stop";
			remember();
		}
		Talk::log().line("it does not go over to another song while it plays; it is stopped first");
		straight = false;
		stop_player(true);
		said = tell("SetAVTransportURI", {{"InstanceID", "0"}, {"CurrentURI", address}, {"CurrentURIMetaData", described}}, 12000);
		if (said.ok) said = tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}}, 12000);
	}
	{
		std::lock_guard lock(mutex_);
		straight_ = straight;
	}
	if (!said.ok) {
		std::string what;
		{
			std::lock_guard lock(mutex_);
			what = what_goes_out();
			refused_code_ = said.code;
		}
		// It answered, and the answer was no; or it could not be reached.
		return done(false, player.name + " did not take what it was sent (" + what + "): " + said.what, said.status != 0);
	}
	done(true, {}, false);
	// A pause that came while it was being told found nothing to pause yet: it is the player's now.
	const auto paused = [&] {
		std::lock_guard lock(mutex_);
		return paused_ && live_ && told_;
	};
	if (paused()) {
		tell("Pause");
		if (!paused()) tell("Play", {{"InstanceID", "0"}, {"Speed", "1"}});       // (and ended meanwhile)
	}
	return true;
}

// The end of a stream. With `tell_player`, the player is told to stop and has let go of the
// stream before it is ended here: ended under a player that is in the middle of it, and the
// order to stop a moment behind, is what the first version did.
// (After a jump one that takes what it is sent as a file plays on for the moment until it is told of what comes now.)
void UpnpOutput::end_stream(bool tell_player, bool jump) {
	bool was_told = false, ending_it = false;
	{
		std::unique_lock lock(mutex_);
		// One of our threads may be telling the player about this stream just now: that first.
		changed_.wait(lock, [&] { return !announcing_ && !offering_; });
		const bool begins = seconds_between(told_at_, Clock::now()) < kBegins && !place_.counting();       // (no sound yet)
		const bool plays_on = jump && open_ && !paused_ && !failed_ && !left_ && (live_ && told_ ? ((as_file_ && state_ == "PLAYING") || begins) && at_ < parts_.size() : kept_.has_value());
		if (plays_on) {
			if (live_ && told_) {
				const bool next_told = at_ + 1 < parts_.size() && parts_[at_ + 1].offered;
				kept_ = Kept{stream_, parts_[at_], as_file_ && parts_[at_].ranged && !next_told, Clock::now()};
				Talk::log().line("a jump: the player plays on until it is told of what comes now");
			}
			kept_->at = Clock::now();
			forget_stream();
			lock.unlock();
			changed_.notify_all();
			return;
		}
		was_told = (live_ && told_ && !left_) || kept_;
		if (kept_) leave_open(kept_->stream, kept_->part);
		else if (was_told && tell_player && at_ < parts_.size()) leave_open(stream_, parts_[at_]);
		if (live_)
			Talk::log().line("the stream ends here (%s): written %.2f s, fetched %.2f s, heard %.2f s", !told_ ? "the player was never told of it" : left_ ? "the player is left to what it does now" : tell_player ? "the player is told to stop first" : "it has run out",
			                 (double)in_stream_ / std::max(1.0, bytes_per_second()), fetched_seconds(), heard_seconds());
		// Nobody tells it anything else until it is at rest and the stream gone: what it says of itself as it stops looked
		// like the end of one track, and it was told of the next.
		ending_it = was_told && tell_player;
		if (ending_it) announcing_ = true;
	}
	// (A player that was never told of the stream has nothing to stop.)
	if (was_told && tell_player) stop_player();
	{
		std::lock_guard lock(mutex_);
		forget_stream();
		kept_.reset();
		if (ending_it) announcing_ = false;
	}
	changed_.notify_all();
}

// The mutex is held.
void UpnpOutput::leave_open(uint64_t stream, const Part& part) {
	if (!as_file_ || part.said == 0 || left_open(stream)) return;
	ended_.push_back({stream, part.name, part.head.size() + part.lead + part.said, kind(), dlna(part.ranged), Clock::now() + std::chrono::milliseconds(kEndedWaits)});
	while (ended_.size() > kEndedAtMost) ended_.pop_front();
}

// The mutex is held.
bool UpnpOutput::left_open(uint64_t stream) const {
	return !stop_ && std::any_of(ended_.begin(), ended_.end(), [&](const Ended& e) { return e.stream == stream && Clock::now() < e.until; });
}

void UpnpOutput::forget_stream() {
	live_ = false;
	told_ = false;
	++stream_;
	log_.clear();
	blocks_.clear();
	parts_.clear();
	borders_.clear();
	at_ = 0;
	log_from_ = sent_ = 0;
	ending_ = false;
	over_ = false;
	played_all_ = false;
	before_ = written_;                            // what was not heard counts as heard: it is gone
	in_stream_ = 0;
}

void UpnpOutput::take_place() {
	const Part& had = kept_->part;
	Part& p = parts_[0];
	if (!kept_->jumps || !about_ || !p.song || !sized() || bare() || about_->entry != had.about.entry || about_->path != had.about.path || about_->title != had.about.title) return;
	// To a whole second, which every player can be told and count; the moment before it is left out.
	const double into = about_->from - had.base, to = std::ceil(into - 0.001);
	const uint64_t whole = had.lead + had.said, lead = (uint64_t)std::llround(std::max(0.0, into) * frames_per_second()) * wire_frame_;
	const uint64_t target = (uint64_t)std::llround(std::max(0.0, to) * frames_per_second()) * wire_frame_;
	if (into < 0 || target + (uint64_t)(2 * frames_per_second()) * wire_frame_ > whole) return;
	p.name = had.name;
	p.head = had.head;
	p.picture = had.picture;
	p.base = had.base;
	p.ranged = true;
	p.lead = lead;
	p.said = whole - lead;
	by_place_ = true;
	jump_to_ = to;
	from_ = std::max(0.0, in_seconds(target) - in_seconds(lead));
	p.zero = from_ - to;
}

void UpnpOutput::not_by_place() {
	by_place_ = false;
	kept_.reset();
	if (parts_.empty()) return;                    // (from its very beginning too: the name it had is one that is waited out, see `stay`)
	Part& p = parts_[0];
	p.name = a_name();
	p.base = p.about.from;
	p.lead = 0;
	p.zero = from_ = 0;
	p.head = beginning(p.said);
}

void UpnpOutput::let_go_of_kept(std::unique_lock<std::mutex>& lock) {
	if (!kept_ || announcing_ || (live_ && told_)) return;
	announcing_ = true;                            // (nobody tells it anything else meanwhile)
	leave_open(kept_->stream, kept_->part);
	lock.unlock();
	stop_player();
	lock.lock();
	if (live_ && by_place_) not_by_place();
	kept_.reset();
	announcing_ = false;
	changed_.notify_all();
}

// The mutex is held.
bool UpnpOutput::note_what_plays() {
	// It plays such a stream: its own count of the time says so. Our clock is no witness, since it
	// runs as well for one that says "playing" and plays nothing; of a player that gives no time,
	// that it goes on so for much longer, and goes on taking music, is.
	const bool plays = place_.counted() > 5.0 || reached_ * 1000 > options_.timeless_ms;
	if (plays && (!plays_well() || !tried_.empty())) {
		if (!plays_well()) well_.push_back(what_goes_out());
		// It was another form that made the difference (or that it was waited for longer), and not that it was sent
		// less by then: from the next stream on it is sent as much as before.
		if (!tried_.empty() && (way_ != first_way_ || patient_)) limit_ = first_limit_;
		tried_.clear();
		tried_ways_.clear();
		remember();
	}
	if (plays) begun_again_.clear();
	// It was surely heard: for so long that a player which only showed an error would have been at rest again, or to
	// the end of what there was.
	if (!plays_surely() && (place_.counted() * 1000 > options_.sure_ms || reached_ * 1000 > options_.timeless_ms ||
	                        (plays && over_ && reached_ + kNearTheEnd >= (double)in_stream_ / std::max(1.0, bytes_per_second())))) {
		surely_.push_back(what_goes_out());
		remember();
	}
	return plays;
}

void UpnpOutput::close() {
	{
		std::lock_guard lock(mutex_);
		if (!open_) return;
		// (Played to its end between two looks.)
		if (live_ && over_ && played_out()) note_what_plays();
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

// What a player has long since fetched is let go, a mebibyte at a time: each time, all that is
// kept moves (16 MiB, which done at every write was most of what this output cost).
void UpnpOutput::let_go_of_old() {
	if (sent_ <= log_from_ + kReplay + (1u << 20)) return;
	const size_t gone = (size_t)(sent_ - kReplay - log_from_);
	log_.erase(log_.begin(), log_.begin() + (ptrdiff_t)gone);
	log_from_ += gone;
}

bool UpnpOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	for (size_t done = 0;;) {
		size_t n = bytes - done;
		{
			std::lock_guard lock(mutex_);
			// Another track begins here, or in the middle of what is written.
			while (!borders_.empty() && borders_.front().first <= written_) {
				const Coming coming = std::move(borders_.front().second);
				borders_.pop_front();
				if (live_ && !over_ && in_stream_ > 0) next_part(coming);
				about_ = coming;
			}
			if (!borders_.empty()) n = (size_t)std::min<uint64_t>(n, borders_.front().first - written_);
		}
		if (!write_some(data + done, n, abort)) return false;
		done += n;
		if (done >= bytes) return true;
	}
}

bool UpnpOutput::write_some(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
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
			// (One that has a length is not at its end for the player: it is told to stop first.)
			if (live_) {
				const bool tell_it = sized();
				lock.unlock();
				end_stream(tell_it);
				lock.lock();
			}
			new_stream(std::max({Clock::now(), jumped_at_ + std::chrono::milliseconds(kSettle), !kept_ ? jumped_at_ : told_at_ + std::chrono::milliseconds((int)(1000 * kBegins))}));
		}
	}
	const std::vector<uint8_t> wire = for_the_wire(data, bytes);
	std::unique_lock lock(mutex_);
	const size_t room = (size_t)(kAhead * frames_per_second()) * wire_frame_;
	const Clock::time_point waits_from = Clock::now();
	for (;;) {
		if (!open_ || failed_ || abort.load()) return false;
		// (Not during a pause: told what to play, it would play.)
		if (live_ && !told_ && !announcing_ && !paused_ && Clock::now() >= announce_at_) {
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
		// (Between two tracks it may take nothing for as long as it holds of the one it plays, ten seconds and more: what the
		// listener is shown goes on meanwhile, so nobody is kept waiting here for long. A good part of the next is held then.)
		const uint64_t there = log_from_ + log_.size(), held = there - std::max(sent_, std::min(wanted_, there));
		if (held < room || asked_ || there_) break;
		const bool between = at_ + 1 < parts_.size() && sent_ >= std::min(parts_[at_].end, parts_[at_ + 1].start);
		if (between && Clock::now() > waits_from + std::chrono::milliseconds(200) && held < room + (uint64_t)(kHeldAtMost * frames_per_second()) * wire_frame_) break;
		changed_.wait_for(lock, std::chrono::milliseconds(50));
	}
	log_.insert(log_.end(), wire.begin(), wire.end());
	let_go_of_old();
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
		all_gone_out();                                // (its last bytes may have gone out before it was known that they are)
		// A piece so short that the player has not been told of it yet: now, or by watch() when its time has come (not while it
		// still loads what it was told before: one hung over that).
		const bool untold = open_ && live_ && !told_ && !announcing_ && !paused_ && !failed_;
		tell_now = untold && Clock::now() >= announce_at_;
		if (untold && !tell_now) next_ask_ = std::min(next_ask_, announce_at_);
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
	if (!pace_started_) return (uint64_t)((from_ + kLead) * frames_per_second()) * wire_frame_;
	const double seconds = pace_seconds_ + (!paused_ ? seconds_between(pace_at_, Clock::now()) : 0.0) + kLead;
	return (uint64_t)(seconds * frames_per_second()) * wire_frame_;
}

// What the player has come for, in seconds of the stream: it cannot have heard more.
double UpnpOutput::fetched_seconds() const { return in_seconds(sent_); }

double UpnpOutput::in_seconds(uint64_t place) const {
	const double per_second = frames_per_second() * (double)wire_frame_;
	return per_second > 0 ? (double)place / per_second : 0.0;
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

// How far the music goes that the player can have now: to the end of the track it plays, or of the next one where it has
// been told of that. The mutex is held.
uint64_t UpnpOutput::for_the_player() const {
	const uint64_t there = log_from_ + log_.size();
	if (at_ >= parts_.size()) return there;
	const size_t to = at_ + 1 < parts_.size() && parts_[at_ + 1].offered ? at_ + 1 : at_;
	return std::min(there, goes_to(parts_[to]));
}

// A song that has named its length has nothing behind that, though a moment more of music came.
uint64_t UpnpOutput::goes_to(const Part& part) const { return part.song && part.said > 0 ? std::min(part.end, part.start + part.said) : part.end; }

// Whether all there is has gone out: the end of the music. The mutex is held.
void UpnpOutput::all_gone_out() {
	if (over_ || !ending_ || parts_.empty() || sent_ < std::min(goes_to(parts_.back()), log_from_ + log_.size())) return;
	over_ = true;
	over_now();
}

void UpnpOutput::over_now() {
	over_at_ = Clock::now();
	over_left_ = std::max(0.0, (double)in_stream_ / std::max(1.0, bytes_per_second()) - heard_seconds());
}

// (One that has a length is over a little before that: nothing goes out beyond what its head says.)
uint64_t UpnpOutput::longest() const { return sized() ? std::min(options_.longest_wav, said_bytes() - (4u << 20)) : options_.longest_wav; }

bool UpnpOutput::holds(uint64_t bytes) const {
	if (!open_ || !live_ || parts_.empty()) return false;
	const Part& last = parts_.back();
	const uint64_t has = log_from_ + log_.size() - std::min(last.start, log_from_ + log_.size());
	// (A track that turns out to be longer than it said goes on in a stream of its own.)
	if (last.song) return has >= last.said + (uint64_t)(kOffByAhead * frames_per_second()) * wire_frame_;
	return fmt_.kind == SampleKind::PCM && (!bare() || sized()) && has >= bytes;
}

bool UpnpOutput::needs_layout_update() const {
	std::lock_guard lock(mutex_);
	return (open_ && live_ && over_) || (!parts_.empty() && !parts_.back().song && holds(longest() / 4 * 3));
}

bool UpnpOutput::full() const {
	std::lock_guard lock(mutex_);
	return holds(longest());
}

bool UpnpOutput::finished() const {
	std::lock_guard lock(mutex_);
	return played_out();
}

bool UpnpOutput::played_out() const {
	if (!open_ || !live_) return true;
	if (!ending_ || !told_ || at_ + 1 < parts_.size()) return false;
	if (played_all_) return true;
	const size_t frame = std::max<size_t>(1, fmt_.frame_bytes());
	const double least = from_ + place_.at_least(seconds_now(), std::max(0.0, fetched_seconds() - from_));
	const uint64_t heard = (uint64_t)(least * frames_per_second()) * frame;
	const double length = (double)in_stream_ / std::max(1.0, bytes_per_second());
	// The player says it has got to the end (to the frame, but for the rounding of its clock); or
	// everything has gone out and it says it has stopped; or, of a player that says neither, the
	// time it had left has passed and a few seconds more. (Our own clock runs on while a player says that it
	// plays. Of one that said how far it was, and was far from the end, it proves nothing: that one is
	// waited for, and tried again from there if it gets no further, watch().)
	const double confirmed = place_.confirmed();
	const bool can_be = confirmed <= 0 || from_ + confirmed + kNearTheEnd >= length;
	// (Of one that gives no time our clock knows when it said that it plays, and not when its sound began, which may be
	// seconds later: it is told to stop only when those have passed too. What stands behind the music is silence.)
	bool done = confirmed > 0 && can_be && heard + (uint64_t)(0.002 * frames_per_second()) * frame >= in_stream_;
	done = done || (over_ && !paused_ && (state_ == "STOPPED" || state_ == "NO_MEDIA_PRESENT") && reached_ + kNearTheEnd >= length);
	// (Nor of one that still fills up, as it says, and has never said that it plays: nothing of it was heard.)
	const bool still_loads = state_ == "TRANSITIONING" && !place_.counting() && confirmed <= 0;
	done = done || (can_be && over_ && !paused_ && state_ != "PAUSED_PLAYBACK" && !still_loads && seconds_between(over_at_, Clock::now()) > std::min(over_left_, 30.0) + (confirmed > 0 ? 3.0 : kBeginsLate));
	played_all_ = done;
	return done;
}

void UpnpOutput::discard() {
	end_stream(true, true);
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
		std::unique_lock lock(mutex_);
		if (paused_ == paused) return;
		// The place stands at once, whatever the player says a moment later; and so does the pace.
		stand(paused);
		paused_at_ = Clock::now();
		there_.reset();
		if (paused && kept_) let_go_of_kept(lock);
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
		if (!paused && live_ && !told_) next_ask_ = ordered_at_;       // a stream it has not been told of yet: now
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
	hands_there_ = hands_there_ || !paused;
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
	from_ = parts_[at_].zero = in_seconds(at);
	parts_[at_].from = at;
	parts_[at_].lead = 0;                          // (and it counts from there: it cannot be told to jump in it any more)
	parts_[at_].ranged = false;
	Talk::log().line("  it begins again: its zero is %.2f s of the stream from now on", from_);
	oldest_ = fetch;
	fetching_ = 0;                                 // (this one is counted by who calls)
	let_go_at_ = -1;
	beyond_ = 0;
	place_.begin(seconds_now() - seconds_between(since, now));
	sent_ = got_ = sent_seen_ = at;
	confirmed_seen_ = sure_ = 0;
	moves_on_.begin_again();
	over_ = false;
	pace_started_ = true;
	pace_seconds_ = from_;
	pace_at_ = since;
	in_hand_ = usual_ = hands_ = 0;
	looks_ = 0;
	stopped_within_ = -1;
	went_ = false;
	went_at_ = short_at_ = Clock::time_point();
	began_ = idle_since_ = answered_ = now;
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
		p.text = "DSD as it is to " + player_.name + " over the network" + by() + " (" + what_goes_out() + ")" + kPlayedThere;
		p.unchanged = true;
		p.sent = {form_ == "dsf" ? SentAway::Form::Dsf : SentAway::Form::Dsdiff, player_.name, options_.by, fmt_.rate, 0, true, false};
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
	const bool as_it_is = gain == 1.0 && !dither_;
	const std::string there = player_.name + " over the network" + by() + " (" + what_goes_out() + (as_it_is ? "" : " with dither") + ")" + kPlayedThere;
	p.text = text + (as_it_is ? "as it is to " : "to ") + there;
	if (as_it_is) p.text_untouched = "every sample unchanged to " + there;
	p.sent = {bare() ? SentAway::Form::Bare : sized() ? SentAway::Form::Wav : SentAway::Form::EndlessWav, player_.name, options_.by, fmt_.rate, wire_bits_, as_it_is, false};
	p.changes = (gain != 1.0 ? 1 : 0) + (dither_ ? 1 : 0);
	p.unchanged = p.changes == 0;
	p.own_gain = gain;
	return p;
}

// One player's coming for a stream, on a thread of the door's: answered for as long as the stream goes.
void UpnpOutput::answer(net::Stream& connection, const HttpRequest& request) {
	Talk& log = Talk::log();
	static std::atomic<unsigned> comings{0};
	const unsigned coming = ++comings;             // its number, in what is written down
	if (log.on()) {
		std::string with;
		for (const auto& [name, value] : request.headers) with += "; " + name + ": " + value;
		log.line("[%u] the player comes: %s %s%s", coming, request.method.c_str(), request.target.c_str(), with.c_str());
	}
	const auto refuse = [&](int status, uint64_t length = 0) {
		log.line("[%u] answered: %d", coming, status);
		HttpHeaders headers = {{"Content-Length", "0"}, {"Connection", "close"}};
		if (length) headers.emplace_back("Content-Range", "bytes */" + std::to_string(length));
		const std::string head = http_head(status, headers);
		connection.write_all(head.data(), head.size(), 2000);
	};
	if (request.method != "GET" && request.method != "HEAD") return refuse(405);
	uint64_t stream = 0, at = 0, mine = 0;
	size_t which = 0;                              // of the addresses the stream has
	bool again = false;                            // whether this is the player beginning anew is not known yet ...
	Clock::time_point since;                       // ... it came then
	std::vector<uint8_t> first;                    // what stands at the beginning of a stream, for one who joins it later
	std::string type, features;
	const Stretch stretch = stretch_asked(request);
	bool partial = false, with_length = false, ranged = false;
	bool looks = false;                            // it looks at the beginning of a track it is in the middle of
	uint64_t asked_at = 0, said = 0;               // the byte it asked for as it counts them, and how long the stream says it is
	uint64_t left = UINT64_MAX;                    // how many bytes it is to have, the beginning among them
	uint64_t silence = 0;                          // it looks at the end of the file: so many bytes of what stands there
	std::optional<Ended> over;                     // it asks for a song it was taken away from
	{
		std::lock_guard lock(mutex_);
		const std::string wanted = request.target.substr(0, request.target.rfind('.'));
		for (const Ended& e : ended_)
			if ("/stream/" + e.name == wanted && left_open(e.stream)) over = e;
	}
	if (over) return stay(connection, request, *over, coming);
	{
		std::lock_guard lock(mutex_);
		const auto asks_for = [&](const Part& p) {
			const std::string wanted = "/stream/" + p.name + ".";
			return request.target.compare(0, wanted.size(), wanted) == 0;
		};
		while (live_ && which < parts_.size() && !asks_for(parts_[which])) ++which;
		if (!live_ || which >= parts_.size()) return refuse(404);
		// A track that was heard to its end is not given again: some come for it once more when it is over, and would
		// play it twice.
		if (which < at_) {
			log.line("[%u] (that track is over)", coming);
			return refuse(404);
		}
		Part& p = parts_[which];
		stream = stream_;
		type = kind();
		features = dlna(p.ranged);
		// (Behind the head lies what the player has had, or passed over, where it jumped into the track by itself.)
		const uint64_t head = p.head.size() + p.lead;
		with_length = p.said > 0;
		said = head + (with_length ? p.said : 0xFFFFFFFFull);
		ranged = p.ranged;
		if (request.method == "GET" && with_length && stretch.asked && !stretch.from_the_end && stretch.from == 0 && stretch.last == UINT64_MAX && !as_file_) {
			as_file_ = true;
			remember();
		}
		// "bytes=N-": on from there, if it is still kept. Without it: from the beginning, or,
		// once the beginning is no longer kept, from where the music is now, with a beginning of its own.
		const uint64_t kept_to = std::min(p.end, log_from_ + log_.size());
		if (stretch.asked && with_length) {
			// As of any file that has a length: the stretch, and the answer names it.
			asked_at = !stretch.from_the_end ? stretch.from : said - std::min(said, stretch.from);
			if (asked_at >= said) return refuse(416, said);
			const uint64_t last = stretch.from_the_end ? said - 1 : std::min(stretch.last, said - 1);
			left = last - asked_at + 1;
			partial = true;
			// Some look for names at the end of a file. There are none; what is not here yet is given as silence.
			// (What the player goes on with a little beyond what there is yet, in a track it jumped in: that is waited for.)
			const bool soon = p.lead > 0 && asked_at >= head && left > (64 << 10) && p.from + (asked_at - head) <= kept_to + (uint64_t)((kLead + 3) * frames_per_second()) * wire_frame_;
			if (soon) wanted_ = p.from + (asked_at - head);
			if (!soon && asked_at > head && p.from + (asked_at - head) > kept_to) {
				if (said - asked_at > (1u << 20)) return refuse(416, said);
				silence = left;
			}
		} else {
			asked_at = stretch.asked && !stretch.from_the_end ? stretch.from : 0;
			if (with_length) left = said;
		}
		const bool here = which == at_;
		const double heard = heard_seconds();
		since = Clock::now();
		const uint64_t unit = wire_unit();
		const auto whole = [&](uint64_t place) { return p.start + (place - std::min(place, p.start)) / unit * unit; };
		const bool anew = asked_at == 0 && here && p.came && told_ && request.method == "GET" && heard - std::max(p.zero, from_) >= 1.0;
		if (silence > 0) {
			// (no part of the stream)
		} else if (p.lead > 0 && asked_at < head && !anew) {
			// What it was told to pass over: a moment of silence where that is short (it jumps to a place a little before the
			// one it was told); else it looks at the beginning, and comes again for what it is to play.
			partial = partial || asked_at > 0;
			at = p.from;
			if (asked_at >= p.head.size() && head - asked_at <= (uint64_t)(3 * frames_per_second()) * wire_frame_) {
				first.assign((size_t)(head - asked_at), 0);
			} else {
				looks = true;
				if (asked_at < p.head.size()) first.assign(p.head.begin() + (ptrdiff_t)asked_at, p.head.end());
				first.resize(first.size() + (size_t)std::min<uint64_t>(64 << 10, head - asked_at - first.size()), 0);
			}
		} else if (asked_at > 0 && asked_at >= head) {
			at = p.from + (asked_at - head);
			if (at < log_from_ || (at > kept_to && at != wanted_)) return refuse(416, with_length ? said : 0);
			partial = true;
		} else if (anew) {
			// (Or it has all of it, and plays it: it comes for it a second time, to play it again.)
			const bool followed = at_ + 1 < parts_.size();
			const uint64_t ends = followed ? std::min(p.end, parts_[at_ + 1].start) : ending_ ? kept_to : UINT64_MAX;
			if ((followed && heard + 0.5 >= in_seconds(ends)) || (p.song && !paused_ && state_ == "PLAYING" && sent_ >= ends)) {
				log.line("[%u] (that track is over)", coming);
				return refuse(404);
			}
			// It was in the middle of the stream and asks for its beginning: paused or stopped at its
			// own remote and set going again (many can pause only what names its end, and stop and begin
			// again what does not). It goes on where the music was, and not at the beginning, with a
			// beginning of its own; and it will count from zero.
			first = p.head;
			at = whole((uint64_t)(left_at() * frames_per_second()) * wire_frame_);
			if (at < log_from_) at = whole(log_from_ + unit - 1);
			at = std::min(at, whole(std::max(kept_to, p.start)));
			again = left > (64 << 10);                 // (and not for a look at its first bytes)
		} else if (log_from_ > p.from) {
			first = p.head;
			at = whole(std::max(sent_, log_from_ + unit - 1));
		} else {
			first.assign(p.head.begin() + (ptrdiff_t)std::min(asked_at, head), p.head.end());
			at = p.from;
			partial = partial || asked_at > 0;
		}
		if (here && !came_ && !looks) {
			pace_started_ = true;
			pace_seconds_ = from_;
			pace_at_ = Clock::now();
		}
		if (here && !looks) {
			came_ = true;
			if (by_place_) kept_.reset();                 // (the connections of before the jump end now)
			by_place_ = false;
		}
		ever_came_ = true;
		if (request.method == "GET" && silence == 0 && !looks) {
			if (!p.came) {
				p.came = true;
				p.came_at = heard;
				// (A moment of nothing between the two, then.)
				if (which == at_ + 1 && p.offered && heard >= in_seconds(p.start) - 0.05) place_.not_beyond(seconds_now(), in_seconds(p.start) - from_);
				// It lets go of the one before though it has not had all of that: it does not play that to its end.
				p.instead = which == at_ + 1 && parts_[at_].sent < std::min(parts_[at_].end, p.start) && (fetching_ == 0 || let_go_at_ >= 0);
			}
			mine = ++fetches_;
			// The connection it had is gone, or it was seen at rest: it begins again. Otherwise it may only be
			// looking at the stream beside playing it: that shows in a moment, by which of the two it takes from.
			if (again && (fetching_ == 0 || state_ != "PLAYING")) {
				again = false;
				begins_again(at, mine, since);
			}
			++fetching_;
		}
	}
	bool all_of_it = false;                        // it has had all the music there is in it
	// Whichever way this ends: where the music was then.
	struct Leaving {
		UpnpOutput& out;
		uint64_t stream;
		uint64_t fetch;
		const bool& all_of_it;
		bool gone = false;                         // noted already
		void served() {                            // it has what it asked for, which was a part: that is no letting go; the mutex is held
			if (gone || fetch == 0 || out.stream_ != stream) return;
			gone = true;
			if (fetch >= out.oldest_) --out.fetching_;
			fetch = 0;
		}
		void note() {                              // the mutex is held
			if (gone || fetch == 0 || out.stream_ != stream) return;
			gone = true;
			if (fetch < out.oldest_) return;
			--out.fetching_;
			if (!out.over_ && !all_of_it) {
				out.let_go_at_ = out.heard_seconds();
				out.let_go_when_ = Clock::now();
				out.let_go_sent_ = out.sent_;
			}
		}
		~Leaving() {
			std::lock_guard lock(out.mutex_);
			const bool before = gone;
			note();
			if (!before || fetch == 0 || out.stream_ != stream || fetch < out.oldest_ || out.over_ || all_of_it) return;
			// Noted when its side ended. What was on its way then may have gone out still; one that went on taking for
			// longer has let go only now.
			if (out.sent_ > out.let_go_sent_ + (256 << 10)) out.let_go_when_ = Clock::now();
			out.let_go_sent_ = out.sent_;
		}
	} leaving{*this, stream, mine, all_of_it};
	HttpHeaders headers = {{"Content-Type", type},
	                       {"Connection", "close"},
	                       {"Cache-Control", "no-cache"},
	                       {"transferMode.dlna.org", "Streaming"},
	                       {"contentFeatures.dlna.org", features}};
	// (As the player counts the bytes, which began again where it did. The last one: as far as the stream says it goes.)
	if (partial) headers.emplace_back("Content-Range", "bytes " + std::to_string(asked_at) + "-" + std::to_string(with_length ? asked_at + left - 1 : std::max(asked_at, said - 1)) + "/" + (with_length ? std::to_string(said) : "*"));
	if (with_length) headers.emplace_back("Content-Length", std::to_string(left));
	// What has a length is taken for something one can jump about in unless it says otherwise (GStreamer, Kodi).
	// Only what went out a while ago can be had again here.
	if (with_length && !partial) headers.emplace_back("Accept-Ranges", ranged ? "bytes" : "none");
	const std::string head = http_head(partial ? 206 : 200, headers);
	uint64_t given = 0;                            // bytes of the stream that it took
	const char* ends = "the player closed the connection";
	if (log.on()) {
		std::string one_line = head.substr(0, head.size() - 4);
		for (size_t n; (n = one_line.find("\r\n")) != std::string::npos;) one_line.replace(n, 2, "; ");
		log.line("[%u] answered from byte %llu on: %s", coming, (unsigned long long)at, one_line.c_str());
	}
	struct Written {
		Talk& log;
		const unsigned coming;
		const uint64_t& given;
		const char*& ends;
		const Clock::time_point since = Clock::now();
		~Written() { log.line("[%u] the connection ends: %s; %llu bytes went out in %.1f s", coming, ends, (unsigned long long)given, seconds_between(since, Clock::now())); }
	} written{log, coming, given, ends};
	const auto note_taken = [&] {                  // the mutex is held
		if (!log.on() || stream_ != stream) return;
		const auto one = std::find_if(taken_.begin(), taken_.end(), [&](const auto& t) { return t.first == coming; });
		if (one == taken_.end()) taken_.emplace_back(coming, given);
		else one->second = given;
	};
	if (!connection.write_all(head.data(), head.size(), 5000)) return;
	if (request.method == "HEAD") {
		ends = "it asked for the head alone";
		return;
	}
	if (silence > 0) {
		const std::vector<uint8_t> nothing(silence, 0);
		if (connection.write_all(nothing.data(), nothing.size(), 5000)) ends = "it looked at the end of the file";
		return;
	}
	if (first.size() > left) first.resize((size_t)left);
	if (!first.empty() && !connection.write_all(first.data(), first.size(), 5000)) return;
	left -= first.size();
	if (looks) {
		std::unique_lock lock(mutex_);
		for (int n = 0; n < 100 && !stop_ && stream_ == stream && !connection.ended(); ++n) changed_.wait_for(lock, std::chrono::milliseconds(50));
		ends = "it looked at the beginning of the file";
		return;
	}
	Reader reader(*this);
	const uint64_t began_at = at;
	Clock::time_point trickled = Clock::now();
	uint64_t beyond = 0;                           // bytes of silence that went out behind the music
	std::vector<uint8_t> piece;
	// What is sent at the pace of the music goes in pieces of a twentieth of a second (or of 64 KiB,
	// whichever is less). Sent as soon as anything at all is due, it went a few bytes at a time, as
	// fast as the system took them, wherever a send takes longer than a frame lasts: a whole core
	// busy while a player that would take more played.
	const uint64_t step = std::min<uint64_t>(64 << 10, std::max<uint64_t>(1, (uint64_t)(frames_per_second() / 20) * wire_frame_));
	uint64_t passed = 0, from_here = 0;            // where its track's audio began in the stream it came for, and how much of the track lay before that
	{
		std::lock_guard lock(mutex_);
		if (stream_ == stream && which < parts_.size()) passed = parts_[which].lead, from_here = parts_[which].from;
	}
	for (;;) {
		{
			std::unique_lock lock(mutex_);
			for (;;) {
				// The listener has jumped, and the player plays on until it is told: its connection waits. One that jumps
				// within what it has fetched goes on reading here; any other comes anew, and this one is over then.
				if (!stop_ && stream_ != stream && kept_ && kept_->stream == stream) {
					if (connection.ended()) {
						ends = "the player let go of it after the jump";
						return;
					}
					const uint64_t in_track = passed + (at - std::min(at, from_here));
					if (live_ && told_ && by_place_ && !came_ && at_ == 0 && !paused_ && beyond == 0 && in_track >= parts_[0].lead && seconds_between(jumped_there_, Clock::now()) > 1.5) {
						stream = leaving.stream = stream_;
						which = 0;
						at = wanted_ = in_track - parts_[0].lead;
						mine = leaving.fetch = ++fetches_;
						leaving.gone = false;
						++fetching_;
						passed = parts_[0].lead, from_here = 0;
						came_ = parts_[0].came = true;
						parts_[0].came_at = heard_seconds();
						sent_ = got_ = std::max(sent_, std::min(at, log_from_ + log_.size()));
						pace_started_ = true;
						pace_seconds_ = from_;
						pace_at_ = jumped_there_;
						again = false;
						kept_.reset();
						by_place_ = false;
						log.line("[%u] it goes on with what it had fetched: from byte %llu of the stream on", coming, (unsigned long long)at);
						changed_.notify_all();
						continue;
					}
					changed_.wait_for(lock, std::chrono::milliseconds(50));
					continue;
				}
				// The song it was taken away from: it lets go of that by itself.
				if (stream_ != stream && left_open(stream)) {
					if (connection.ended()) {
						ends = "the player let go of the song before";
						return;
					}
					changed_.wait_for(lock, std::chrono::milliseconds(50));
					continue;
				}
				if (left == 0) {
					all_gone_out();                        // (what has its true length ends here, and not with silence)
					// What is on its way still is not the player's yet: how much it has in hand is asked for as long as that is so.
					if (const uint64_t under_way = beyond > 0 || stop_ || stream_ != stream || which < at_ || connection.ended() ? 0 : connection.unconfirmed(); under_way > 0) {
						got_ = std::max(got_, at - std::min(at, under_way));
						changed_.wait_for(lock, std::chrono::milliseconds(50));
						continue;
					}
					if (stream_ == stream) got_ = std::max(got_, at);
					leaving.served();
					ends = "it has the part it asked for";
					return;
				}
				if (stop_ || stream_ != stream || mine < oldest_ || which < at_) {
					ends = stream_ != stream ? "closed here: the stream is no more" : which < at_ ? "closed here: that track is over" : "closed here: the player has begun the stream again";
					return;
				}
				// (the stream is no more, or the player has begun it again: the connection ends, and with it what the player was fetching)
				if (connection.ended()) {
					if (!leaving.gone) log.line("[%u] the player's side of the connection has ended, at byte %llu", coming, (unsigned long long)at);
					leaving.note();
					reader.gone();
				}        // let go of, most likely (or only its asking is over: then it goes on taking)
				if (again && seconds_between(since, Clock::now()) > 1.0) {
					again = false;
					if (older_took_ <= since + std::chrono::milliseconds(300)) {
						const uint64_t reached = at;
						begins_again(began_at, mine, since);
						fetching_ = 1;
						sent_ = std::max(sent_, reached);
					}
				}
				got_ = std::max(got_, std::min(at, at + beyond - std::min<uint64_t>(at + beyond, connection.unconfirmed())));
				// Where its music ends, as far as is known; and what of it may go out now. The last moment of a track waits
				// until the player has been told of the next one, or there is none (kTail).
				const Part& p = parts_[which];
				const bool last = which + 1 == parts_.size();
				const uint64_t in_log = log_from_ + log_.size(), end = last && ending_ ? std::min(p.end, in_log) : p.end;
				const bool waits = p.song && takes_next() && (last ? !ending_ : !parts_[which + 1].offered && !parts_[which + 1].by_order);
				uint64_t kept = std::min(in_log, end);
				if (waits) kept = std::min(kept, p.start + p.said - std::min(p.said, (uint64_t)(kTail * frames_per_second()) * wire_frame_));
				if (at < log_from_ && at < end) {             // fell behind what is kept: cannot be
					ends = "closed here: what it wants next is no longer kept";
					return;
				}
				// At the pace of the music, with some seconds in hand.
				const uint64_t limit = paced_limit();
				const bool ahead = limit < at + beyond + step;
				// A piece, or what is left of the music if it ends with less.
				if (at < kept) {
					if (!ahead || (kept == end && limit >= kept)) {
						const size_t from = (size_t)(at - log_from_);
						const size_t n = (size_t)std::min<uint64_t>({kept - at, 64 << 10, limit - at, left});
						piece.assign(log_.begin() + (ptrdiff_t)from, log_.begin() + (ptrdiff_t)(from + n));
						break;
					}
				} else if (at >= end) {
					all_of_it = true;
					all_gone_out();
					// What has said how long it is does not end before that: some take that for a fault, and
					// throw away what they hold. Silence follows, until the player is told to stop.
					if (!with_length || in_seconds(beyond) > kMostSilence) {
						ends = "all of the music has gone out";
						return;
					}
					if (!ahead) {
						piece.assign((size_t)std::min(step, left), 0);
						break;
					}
				}
				// During a pause a little every now and then: a player that waits for something for a minute or two takes the
				// connection for broken, and shows an error.
				if (paused_ && at < kept && seconds_between(std::max(trickled, paused_at_), Clock::now()) > 2.0) {
					trickled = Clock::now();
					const size_t from = (size_t)(at - log_from_);
					piece.assign(log_.begin() + (ptrdiff_t)from, log_.begin() + (ptrdiff_t)(from + (size_t)std::min<uint64_t>({kept - at, kTrickle, left})));
					break;
				}
				if (at >= kept) short_at_ = Clock::now();
				changed_.wait_for(lock, std::chrono::milliseconds(ahead ? 20 : 100));
			}
		}
		// A player takes what it has room for, and nothing at all while it is paused: that is no fault.
		size_t done = 0;
		while (done < piece.size()) {
			const long n = connection.write_some(piece.data() + done, piece.size() - done, 250);
			if (n < 0) return;
			{
				std::lock_guard lock(mutex_);
				if (!stop_ && stream_ != stream && ((kept_ && kept_->stream == stream) || left_open(stream))) {
					(all_of_it ? beyond : at) += (uint64_t)n;
					left -= (uint64_t)n;
					break;                                 // (after a jump: it waits, above)
				}
				if (stop_ || stream_ != stream || mine < oldest_ || which < at_) {
					ends = "closed here: the stream is no more, or was begun again, or the player is further on";
					return;
				}
				if (n > 0) {
					given += (uint64_t)n;
					note_taken();
					if (mine != fetches_) older_took_ = Clock::now();
					(all_of_it ? beyond : at) += (uint64_t)n;
					left -= (uint64_t)n;
					sent_ = std::max(sent_, at);
					if (which < parts_.size()) parts_[which].sent = std::max(parts_[which].sent, at);
				}
				got_ = std::max(got_, std::min(at, at + beyond - std::min<uint64_t>(at + beyond, connection.unconfirmed())));
			}
			if (n > 0) {
				done += (size_t)n;
				changed_.notify_all();
			}
		}
	}
}

// It asks for more of a song it was taken away from: it is answered as before, and nothing comes. It lets go of that when
// its player has gone on.
void UpnpOutput::stay(net::Stream& connection, const HttpRequest& request, const Ended& over, unsigned coming) {
	const Stretch stretch = stretch_asked(request);
	const uint64_t from = stretch.asked && !stretch.from_the_end ? std::min(stretch.from, over.whole - 1) : 0;
	HttpHeaders headers = {{"Content-Type", over.type}, {"Connection", "close"}, {"Cache-Control", "no-cache"}, {"transferMode.dlna.org", "Streaming"}, {"contentFeatures.dlna.org", over.features}};
	if (stretch.asked) headers.emplace_back("Content-Range", "bytes " + std::to_string(from) + "-" + std::to_string(over.whole - 1) + "/" + std::to_string(over.whole));
	headers.emplace_back("Content-Length", std::to_string(over.whole - from));
	const std::string head = http_head(stretch.asked ? 206 : 200, headers);
	Talk::log().line("[%u] it was taken away from that song: it is kept waiting until it lets go", coming);
	if (!connection.write_all(head.data(), head.size(), 5000) || request.method == "HEAD") return;
	Reader reader(*this);
	std::unique_lock lock(mutex_);
	while (left_open(over.stream) && !connection.ended()) changed_.wait_for(lock, std::chrono::milliseconds(50));
	Talk::log().line("[%u] the connection ends: %s", coming, connection.ended() ? "the player let go of the song before" : "closed here");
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
			// A jump, and nothing comes behind it: it does not play on for that.
			if (kept_ && !live_ && seconds_between(kept_->at, now) > 1.5) let_go_of_kept(lock);
			if (!open_ || !live_ || failed_) continue;
			if (!told_) {
				// A stream the player has not been told of: when it is time, and nobody else is at it.
				if (announcing_ || paused_ || now < announce_at_) {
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
		std::unique_lock lock(mutex_);
		if (stream != stream_ || !live_ || !told_ || announcing_) continue;
		const Clock::time_point now = Clock::now();
		// A player that is slow to answer is busy: it is left alone as long as the answers took
		// before it is asked again. (An AV receiver took 0.5 to 1 second an answer while it
		// filled its buffer, and 5 to 15 milliseconds afterwards.)
		next_ask_ = std::max(next_ask_, now + std::chrono::milliseconds((int)(1000 * seconds_between(asked_from, now))));
		bool another = false;                          // (seen in this look)
		if (info.ok) {
			state_ = info.value("CurrentTransportState");
			answered_ = now;
			// What it says about where it is, if it speaks of this stream (player_place.h).
			const std::string of = place.ok ? place.value("TrackURI") : std::string();
			const double time = place.ok ? upnp_seconds(place.value("RelTime")) : -1.0;
			// Between two tracks: which of them it plays, and whether it is to be told of the next one.
			const size_t was_at = at_;
			// (Not where something else has it now, which a Cast device says: that stop is no end of a track.)
			if (info.value("TakenOver") != "1" && at_border(lock, state_ == "STOPPED" || state_ == "NO_MEDIA_PRESENT", of, time)) continue;
			const bool of_this = std::any_of(parts_.begin(), parts_.end(), [&](const Part& p) { return of.find(p.name) != std::string::npos; });
			// It named this stream as what it plays, and names something else now.
			ours_ = ours_ || of_this;
			another = ours_ && !of.empty() && !of_this;
			if (of_this) other_since_.reset();
			else if (another && !other_since_) other_since_ = now;
			// (In seconds of the stream, wherever the player's own count begins.)
			// (One that has never named this stream, though it came for it, and goes on naming what it had before while it says that it
			// plays: that name says nothing. It was waited for without an end.)
			if (ours_ || of.empty() || !came_ || state_ != "PLAYING" || of != old_name_) old_name_ = !ours_ && came_ && state_ == "PLAYING" ? of : std::string(), old_since_ = now;
			const bool old_name = !old_name_.empty() && seconds_between(old_since_, now) * 1000 > options_.names_ms;
			place_.said(seconds_now(), state_, time >= 0 ? time + parts_[at_].zero - from_ : time, of_this || old_name || (of.empty() && !other_since_));
			if (at_ != was_at) time_ = -1;
			// It plays the track it went on to: so that is how it does it.
			if (!next_seen_.empty() && place_.playing() && heard_seconds() > parts_[at_].zero + 3.0) {
				if (next_ != next_seen_) {
					next_ = next_seen_;
					remember();
				}
				next_seen_.clear();
			}
			if (time_ >= 0 && time != time_) ++time_moves_;
			time_ = time;
			// The next track, while it is known to play this one.
			lock.unlock();
			offer_next();
			lock.lock();
			if (stream != stream_ || !live_ || !told_) continue;
		}
		if (over_ && state_ == "PAUSED_PLAYBACK") over_now();      // paused at the player itself: what is left waits with it
		const bool idle = state_ == "STOPPED" || state_ == "NO_MEDIA_PRESENT";
		// What is done at the player's own remote holds here too: paused there, and set going again (also
		// after a pause from here, once it has been seen at rest: one that cannot pause plays on). What
		// it says in the moment after an order from here may be about before.
		if (info.ok) {
			const bool settled = seconds_between(ordered_at_, now) > 2.0;
			if (paused_ && (idle || state_ == "PAUSED_PLAYBACK")) rested_ = true;
			if (settled && !paused_ && state_ == "PAUSED_PLAYBACK" && place_.counting() && (got_on() || plays_well() || plays_surely())) done_there(true);
			else if (settled && paused_ && rested_ && state_ == "PLAYING" && !another) done_there(false);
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
		const bool plays = note_what_plays();
		went_on_ = went_on_ || place_.counted() > 0;
		if (Talk::log().on()) {
			std::string each;
			for (const auto& [coming, bytes] : taken_) each += (each.empty() ? "; taken by [" : ", [") + std::to_string(coming) + "] " + std::to_string(bytes);
			Talk::log().line("  the place: %.2f s heard; fetched %.2f s, written %.2f s; in hand %.2f s, mostly %.2f s%s", heard_seconds(), fetched_seconds(), (double)in_stream_ / std::max(1.0, bytes_per_second()), in_hand_, usual_, each.c_str());
		}
		// It answers nothing any more: gone (switched off, off the network, or its network part has stopped).
		if (!info.ok && seconds_between(answered_, now) * 1000 > options_.gone_ms) {
			fail(player.name + " does not answer any more. If it does not come back by itself, switch it off and on: its network part may have stopped");
			continue;
		}
		// Told of another song while it played: whether it goes on with that, which is seen in a few seconds.
		if (straight_ && !paused_ && info.ok) {
			const bool gone = came_ && fetching_ == 0 && let_go_at_ >= 0 && sent_ == let_go_sent_ && !over_ && seconds_between(let_go_when_, now) > 2.5;
			if (place_.counted() > 3.0) {
				straight_ = false;
				if (over_way_.empty()) {
					over_way_ = "straight";
					remember();
				}
			} else if (((idle || info.value("CurrentTransportStatus") == "ERROR_OCCURRED") && seconds_between(began_, now) > 2.0) || gone || (!came_ && seconds_between(began_, now) * 1000 > options_.patience_ms / 2) || (time_moves_ == 0 && seconds_between(began_, now) > 10.0 && time_ >= 0)) {
				straight_ = false;
				over_way_ = "stop";
				retry_ = another_ = true;
				remember();
				place_.stopped_at(seconds_now(), 0);
				fail(player.name + " did not go on after the jump; it is sent the music anew from the same place");
				continue;
			}
		}
		const bool dsd = fmt_.kind == SampleKind::DSD;
		// A form of DSD stream it has played for a while is the one for it from now on.
		if (dsd && plays) proven_ = form_;
		// Told to fetch a DSD stream, and never came: it does not take the form. (Sooner, if it
		// has come for other streams: then no firewall keeps it out.)
		if (dsd && !came_ && !paused_ && seconds_between(began_, now) * 1000 > (ever_came_ ? options_.patience_ms / 2 : options_.patience_ms)) {
			not_this(player.name + " did not come for what it was told to fetch (" + what_goes_out() + ")");
			continue;
		}
		// Told to fetch it, and says that it cannot play it, or has come for other streams and not for this one (which
		// is no firewall's doing then); or, further below, fills up for ever: it is sent the next form, as one that
		// says no or stops is. (A television showed "network error" at 176.4 kHz and was left at that.)
		// It plays nothing, whatever it says and counts: none of this stream has been heard. (What it has surely played
		// before it did not lose its liking for: the same again, from where the music it had was over.)
		const auto nothing_heard = [&](const std::string& what) {
			const bool surely = plays_surely();
			place_.stopped_at(seconds_now(), surely ? std::max(0.0, in_seconds(got_) - from_) : 0.0);
			if (!surely) return not_this(what);
			retry_ = true;
			fail(what);
		};
		const bool at_rest_in_error = idle && place_.confirmed() > 0 && !plays_surely();
		const bool in_error = info.ok && info.value("CurrentTransportStatus") == "ERROR_OCCURRED" && (!place_.confirmed() || at_rest_in_error) && !paused_ && !another;
		if (!in_error) error_since_.reset();
		else if (!error_since_) error_since_ = now;
		if (in_error && !dsd && seconds_between(began_, now) > 3.0 && seconds_between(*error_since_, now) > 1.5) {
			const std::string what = player.name + " says that it cannot play what it was sent (" + what_goes_out() + ")";
			if (at_rest_in_error) nothing_heard(what);
			else not_this(what);
			continue;
		}
		// It counts on beyond the music it has fetched, and there is more for it here: it is not playing that. (One that shows an
		// error on its screen has let go of the stream, and may go on saying that it plays.)
		const bool beyond = info.ok && came_ && !paused_ && !another && place_.playing() && !over_ && for_the_player() > sent_ &&
		                    place_.confirmed() > in_seconds(got_) - from_ + 2.0;
		beyond_ = beyond ? beyond_ + 1 : 0;
		if (beyond_ >= 2) {
			nothing_heard(player.name + " says that it plays, and has not fetched what it would need for that (" + what_goes_out() + ")");
			continue;
		}
		if (!dsd && !came_ && ever_came_ && !paused_ && seconds_between(began_, now) * 1000 > options_.patience_ms) {
			not_this(player.name + " did not come for what it was told to fetch (" + what_goes_out() + ")");
			continue;
		}
		// It loads what it is known to play, has plenty of it, and does not begin: the same once more.
		const bool loads = info.ok && state_ == "TRANSITIONING" && came_ && !paused_ && !another && !place_.counting() && place_.confirmed() <= 0 && (over_ || fetched_seconds() - from_ >= kLead / 2) && (plays_well() || plays_surely());
		// (One that is known to take its time over it is given twice that.)
		if (info.ok && not_begun_ && !loaded_for_ && state_ == "PLAYING") loaded_for_ = seconds_between(began_, now);
		if (info.ok && place_.counting() && std::exchange(not_begun_, false)) {
			takes_ = std::max(takes_, seconds_between(began_, now));
			loads_for_ = std::max(loads_for_, loaded_for_.value_or(seconds_between(began_, now)));
			++begun_;
			loaded_again_.clear();
		}
		// (One that has always begun soon is not waited for as long: a receiver said "playing" within 0.3 s of nearly every
		// "play", 0.9 s at the most, and where it did not, it never did.)
		const double most = begun_ >= 2 ? std::min(std::max(options_.soon_ms / 1000.0, 2 * loads_for_), std::max(options_.starts_ms / 1000.0, 2 * takes_))
		                                : std::max(options_.starts_ms / 1000.0, 2 * takes_);
		if (loads && seconds_between(began_, now) > most && loaded_again_ != what_goes_out()) {
			char seconds[32];
			std::snprintf(seconds, sizeof seconds, "%.0f seconds", seconds_between(began_, now));
			begun_again_ = loaded_again_ = what_goes_out();
			retry_ = same_again_ = true;
			place_.stopped_at(seconds_now(), 0);
			fail(player.name + " has been filling up for " + seconds + " and does not begin to play what it was sent (" + what_goes_out() + ")");
			continue;
		}
		// Told to jump by itself, and it did not come for what lies there: the ordinary way, then, and from now on.
		if (by_place_ && !came_ && !paused_ && seconds_between(began_, now) * 1000 > options_.patience_ms / 2) {
			offers_seek_ = false;
			retry_ = another_ = true;
			fail(player.name + " did not go on after the jump; it is sent the music anew from the same place");
			continue;
		}
		// Told to fetch the stream, and never came: most often a firewall on this computer.
		if (!came_ && !paused_ && seconds_between(began_, now) * 1000 > options_.patience_ms) {
			fail(player.name + " was told to fetch the music from this computer and has not come for it. A firewall on this computer is the usual reason: it must let the player in at port " +
			     std::to_string(door_->port()) + " (with ufw: sudo ufw allow from " + network_of(own_address_) + " to any port " + std::to_string(door_->port()) + ")");
			continue;
		}
		// Paused at the very beginning, though nobody asked for that here, and no sound has come from it by its own
		// count: it does not play this. (One that is paused at its own remote has got somewhere before. A game console
		// that worked out a length of zero for a WAV without one answered like this for ever, 0.3 s after it was told to
		// play.) It is given a moment to go on; for as long as it still takes music, a longer one.
		// (The silence behind the music is not counted: a system on the way takes it for a player that takes nothing.)
		// (Nor what stands behind a track whose next one it has not been told of.)
		const bool on_its_own = at_ + 1 < parts_.size() && !parts_[at_ + 1].offered;
		const uint64_t music = for_the_player(), taken = std::min(sent_, music);
		const bool more = music > taken;
		const bool rests = info.ok && came_ && !paused_ && !another && state_ == "PAUSED_PLAYBACK" && !got_on() && !plays_well() && !plays_surely();
		if (!rests) rests_since_.reset();
		else if (!rests_since_) rests_since_ = now;
		// (One that is known to play this, and says from its first answer on that it is paused: it is paused there, then, and "play" sets
		// it going. Nothing else said so, and it was waited for without an end.)
		const bool rests_there = info.ok && came_ && !paused_ && !another && state_ == "PAUSED_PLAYBACK" && !rests && !place_.counting();
		if (!rests_there) there_since_.reset();
		else if (!there_since_) there_since_ = now;
		if (rests_there && seconds_between(*there_since_, now) * 1000 > options_.rests_ms) {
			done_there(true);
			continue;
		}
		if (rests_.stalled(rests, sent_ + time_moves_, (int64_t)(1000 * seconds_now()), options_.rests_ms) || (rests && seconds_between(*rests_since_, now) * 1000 > options_.filling_ms)) {
			place_.stopped_at(seconds_now(), 0);
			not_this(player.name + " took the beginning of what it was sent and paused by itself (" + what_goes_out() + ")");
			continue;
		}
		// It says that it plays, took the beginning, and takes nothing more though it may, and the place it gives stands
		// where it was: at zero, at what it had reached in the stream before, or a moment into this one. Or it has let
		// go of the stream and does not come back for more, whatever it says (one that fetches a file in parts comes
		// again before it has played what it has). A slow one goes on taking, or its place moves; one that gives no
		// place and keeps its connection is waited for longer (below). (A television showed "network error" at
		// 88.2 kHz and answered like this for ever.)
		const bool let_go = fetching_ == 0 && let_go_at_ >= 0 && sent_ == let_go_sent_ && !idle && state_ != "PAUSED_PLAYBACK";
		const bool may_take = came_ && !paused_ && !another && more && paced_limit() > sent_ + (64 << 10) && ((place_.playing() && time_ >= 0) || let_go);
		const bool begun_here = place_.counted() > 0;
		const int stands_for = (patient_ ? options_.filling_ms : begun_here ? 2 * options_.stands_ms : options_.stands_ms) + (time_ < 0 ? (int)(1000 * kLead) : 0);
		if (stands_.stalled(may_take, sent_ + time_moves_, (int64_t)(1000 * seconds_now()), stands_for)) {
			const std::string sent = what_goes_out(), again = begun_again_ == sent ? std::string() : sent;
			if (begun_here || plays_well() || plays_surely()) {
				// It is known to play this: the same once more, from its place. Not again and again: it may be showing something
				// else to somebody by now, whatever it answers.
				if (!again.empty() || begun_here || plays_well()) {
					place_.stopped_at(seconds_now(), place_.confirmed());
					retry_ = !again.empty();
					begun_again_ = again;
					fail(player.name + " says that it plays, and has got no further for a while (" + sent + ")" + (retry_ ? "" : ". It was given the same once more, and stood still again: it may be showing something else"));
					continue;
				}
			}
			place_.stopped_at(seconds_now(), 0);
			stood_ = stood_ || !let_go;
			// (Not `not_this` for what it surely played in an earlier run, was given again and does not play now.)
			if (dsd || !plays_surely()) not_this(player.name + (let_go ? " has let go of what it was sent after its beginning (" : " says that it plays, and has only taken the beginning of what it was sent (") + sent + ")");
			else {
				retry_ = another_ = next_form();
				if (!retry_) nothing_played();
				fail(player.name + " says that it plays, and has only taken the beginning of what it was sent (" + sent + ")");
			}
			continue;
		}
		// Whether its sound goes on: from when it has come and has enough to begin with, to the end, while
		// there is more for it here or it has not said that it got to the end. What counts is that it gets
		// further by its own count than it ever was, or, while it says that it plays, goes on taking music
		// (one that plays takes music all the time: at the pace it is given here it never has half a minute
		// of it in hand). What it calls its state is no sound, nor is a count that goes back and forth.
		const double here = (double)in_stream_ / std::max(1.0, bytes_per_second());
		const double confirmed = place_.confirmed();
		const bool waits = more;
		const bool enough = fetched_seconds() >= kLead || here - fetched_seconds() > 0.5 || ending_;
		const bool end_to_come = (over_ && !played_out()) || (on_its_own && !more);
		const bool to_come = place_.playing() ? waits || (end_to_come && confirmed > 0)
		                                      : state_ == "TRANSITIONING" && (place_.counting() ? waits || end_to_come : enough);
		const uint64_t before = came_on_;
		if (place_.playing()) came_on_ += taken - std::min(taken, sent_seen_);
		if (confirmed > confirmed_seen_) came_on_ += (uint64_t)(1000 * (confirmed - confirmed_seen_)) + 1;
		sent_seen_ = taken;
		confirmed_seen_ = std::max(confirmed_seen_, confirmed);
		if (came_on_ != before) sure_ = confirmed > 0 ? confirmed : heard_seconds() - from_;
		// (One that has been waited for so long in one form is not waited for as long in the next.)
		const int fills_for = tried_.empty() || confirmed > 0 || patient_ ? options_.filling_ms : options_.filling_ms / 2;
		if (moves_on_.stalled(came_ && !paused_ && to_come, came_on_, (int64_t)(1000 * seconds_now()), fills_for)) {
			char seconds[32];
			std::snprintf(seconds, sizeof seconds, "%g seconds", fills_for / 1000.0);
			// (One that gives no place: where it was when it last took any, and not where our clock has run to since.)
			place_.stopped_at(seconds_now(), sure_);
			if (other_since_) {
				left_ = true;
				fail(player.name + " played something else when it last said what it plays (another program plays to it), and has got no further with the music from here");
				continue;
			}
			const bool begun = confirmed > 0;
			if (begun) {
				retry_ = true;                         // (one that played is tried again from there)
				fail(player.name + " has got no further for " + seconds + " (" + what_goes_out() + ")");
				continue;
			}
			const std::string what = player.name + " has been filling up for " + seconds + " and does not begin to play what it was sent (" + what_goes_out() + ")";
			if (!dsd && plays_well()) fail(what);
			else not_this(what);
			continue;
		}
		// Another program told it to play something else, and it does: it is left to that.
		const bool at_its_end = over_ && reached_ + kNearTheEnd >= here;
		if (!at_its_end && another && seconds_between(*other_since_, now) > 3.0) {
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
			const bool taken_over = info.value("TakenOver") == "1";        // (a Cast device says that)
			// A stop at its remote ends its connection with it. One that let go of the stream before, and went on for a
			// while saying that it plays, had given it up.
			const bool surely = plays_surely();
			const bool had_let_go = !surely && !taken_over && fetching_ == 0 && let_go_at_ >= 0 && sent_ == let_go_sent_ && seconds_between(let_go_when_, went_at_) > 1.5 && for_the_player() > sent_;
			if (had_let_go) {
				if (idle_for > 2.5) nothing_heard(what);
			} else if (taken_over || ((plays_well() || went_on_) && went_ && !none_came && !ran_dry)) {
				// It has played such a stream for a while (or this one for some seconds, by its own count)
				// and there was music for it: it was stopped
				// there, by a person (many a pause key stops a stream that names no end) or by another
				// program that plays to it. That is somebody's wish, and a pause here: "play" goes on
				// from the place, there or here.
				done_there(true);
				if (surely || taken_over || hands_there_) {
					there_words_ = player.name + " was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place";
				} else {
					// So early nobody can tell: a player that cannot play what it is sent may show that on its own screen
					// alone, and answer as one that was stopped. A pause is right for both; and if it stops early at the
					// same once more, "play" sends it another form.
					const std::string sent = what_goes_out();
					char after[32];
					std::snprintf(after, sizeof after, "%.0f seconds", std::max(1.0, std::round(std::max(reached_, place_.counted()))));
					there_words_ = player.name + " stopped after " + after + " (" + sent + "): at its own controls, or because it cannot play that. Paused here, and \"play\" goes on from this place";
					if (std::exchange(early_, sent) == sent) {
						if (dsd) {
							not_played_.emplace_back(form_, fmt_.rate);
							there_words_ += ", with something else than this";
						} else if (const int before = limit_; next_form()) {
							there_words_ += limit_ > before ? std::string(", with nothing above ") + (limit_ == 1 ? "96 kHz" : "48 kHz and 16 bits") : std::string(", sent in another form");
						} else {
							nothing_played();
						}
					} else if (dsd || fmt_.rate > 48000 || wire_bits_ > 16) {
						there_words_ += ". If it shows an error, it can be sent less (Settings, Output)";
					}
				}
			} else if (idle_for <= 4.0) {
				// (not for long yet)
			} else if (plays_well() && (!went_ || none_came)) {
				// It did not begin what it is known to play, or ran out of it: the same again.
				retry_ = true;
				fail(what);
			} else {
				not_this(what);
			}
		}
		changed_.notify_all();
	}
}

}  // namespace arietta
