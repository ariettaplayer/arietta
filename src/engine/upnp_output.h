// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Playing to a player on the network (a receiver, a streamer, a loudspeaker: upnp.h): Arietta
// plays as it always does, and what would go to a sound device goes out as a stream that the
// player is told to fetch from this computer.
//
// So everything Arietta does is there on such a player too: every kind of file it reads (disc
// images, DST), tracks that follow each other without a gap, the equaliser and the rest. And
// what such a player cannot give is not: the player buffers a few seconds of whatever it
// fetches (a change of volume, a jump or another track is heard that much later than on a
// sound device), and what the player does with the samples is its own affair, which nothing
// here can check.
//
// **DSD goes out as DSD** to a player that says it takes DSD files: the stream is then in the
// form of such a file (DSF, or DSDIFF: dsd_stream.h) and holds the bits as they are, of a
// disc image or a DST file as well. A player that says it takes them and then does not
// (refuses, never comes, falls silent) is sent the other form, and after that PCM; which
// rates it failed at is remembered for as long as this output lives. Such a stream has no
// volume of Arietta's, as on every output that takes DSD.
//
// **PCM goes out in the form of an ordinary file**, from the first try: a WAV under the name the player itself
// lists for it ("audio/x-wav"), which says how long it is, in its head, with the answer and in its description
// alike. (A stream of music has no length of its own: it says just under 2 GiB, hours of a CD, and a new one
// begins before it gets there. When the music in it is over, silence follows until the player has played the
// last of the music and is told to stop, so that it never ends before what it said.)
//
// Players differ in what they take and do not say it beforehand in a way that can be relied on. So one that does
// not play what it was sent, in whatever way that shows (it says no, says that it cannot play it, stops or pauses
// by itself at the beginning, lets go of the stream, never gets any further), is sent it in the next form there
// is, the listener is told, and the music goes on (`SendWay`, `next_form`): the same with nothing above 96 kHz;
// with nothing above 48 kHz and 16 bits; under the other name a WAV has, where the player lists none; without a
// length, as this output first had it; and as bare samples. Each is tried once. When none is left the words say
// what was tried. What it played is kept (`PlayerMemory`), so that it is waited for once.
//
// Some say nothing of it at all: they show an error on their own screen and answer that they play, or that they
// were stopped, as after a key of their remote. What shows it is said where it does (a count beyond what was
// fetched, a connection let go of long before the stop, no sound at all before it); else it is a pause here, with
// words for both, and a second time the next try is another form. The listener can say what a player is sent at the most (Settings,
// Output), and **DSD made into PCM goes at 88.2 or 96 kHz** until the player has shown that it plays more.
//
// How it goes:
// - This computer waits at a port (`Options::port`; the program's one door on the network,
//   lan_door.h) for the player to come. A stream is a
//   name of its own under that port; the player is told the address ("play this") and
//   fetches it. What goes out is the samples as they are, with a header that says what they
//   are (WAV) or bare (16-bit "L16"), for as long as there is music: one stream for all the
//   tracks that are of one kind.
// - What has gone out is kept for a while (`kReplay`): a player that fetches the beginning to
//   look at it and then comes again, or loses the connection, is given the same bytes again.
// - Where the music is at, the player says (it is asked once a second), and in between the
//   clock is trusted. A jump or a skip throws away what the player holds: it is told to stop,
//   and what comes next is a new stream.
// - A player that never comes for the stream is most often kept out by a firewall on this
//   computer; that is said, with the port to let it in at.
//
// The player's own volume is left alone: full volume here must never mean full volume on a
// receiver. The volume of Arietta's own works as on every output, on the samples that go out.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "engine/dither.h"
#include "engine/dsd_stream.h"
#include "engine/lan_door.h"
#include "engine/net.h"
#include "engine/output.h"
#include "engine/player_place.h"
#include "engine/stall_watch.h"
#include "engine/upnp.h"
#include "engine/volume.h"

namespace arietta {

// What a player has shown of itself while it was played to, kept by whoever makes the output for the next one
// (the app: with the output's settings), so that a player which cannot play something is waited for once.
struct PlayerLearnt {
	std::string way;                   // the form in which it played PCM, where that was not the first (`SendWay`: "endless")
	int limit = 0;                     // 1: it was then sent nothing above 96 kHz; 2: nothing above 48 kHz and 16 bits
	std::vector<std::string> plays;    // kinds of audio it surely played ("WAV, 44.1 kHz, 16 bits"), the last ones
	std::vector<std::string> no_dsd;   // forms of DSD it says it takes and did not play: "dsf 2822400"
	// How it goes from one track to the next when it is told of that one ahead: "ahead": it fetches it in time, "late":
	// it goes on to it, after a moment of nothing, "no": it does not, or does something else; "": not seen yet.
	std::string next;
	bool file = false;                 // it takes what it is sent as a file it may ask for any part of ("Range: bytes=0-" at first)
	// How one of those goes to another song in the middle of one: "straight": told of it while it plays, "stop": it has to be
	// stopped first; "": not seen yet.
	std::string over;
	bool less() const { return limit > 0 || way == "bare" || !no_dsd.empty(); }      // it is sent less than its settings say
};
class PlayerMemory {
public:
	PlayerLearnt get() const {
		std::lock_guard lock(mutex_);
		return learnt_;
	}
	void set(PlayerLearnt learnt) {
		std::lock_guard lock(mutex_);
		learnt_ = std::move(learnt);
	}

private:
	mutable std::mutex mutex_;
	PlayerLearnt learnt_;
};

// The forms PCM goes out in, in the order in which they are tried (a player that lists bare samples and no WAV is
// sent those first).
enum class SendWay {
	Wav,                               // with a length, under the name the player lists for a WAV
	OtherName,                         // ... under the other usual name, where it lists none
	Endless,                           // a WAV that says "as long as it goes", and no length with the answer
	Bare,                              // the samples alone ("audio/L16"), with a length: 16 bits, at 44.1 or 48 kHz
};
const char* send_way_name(SendWay way);         // "wav", "other name", "endless", "bare"

class UpnpOutput final : public Output {
public:
	static constexpr uint16_t kPort = 19870;
	struct Options {
		// The player. One that is known by the address of its description alone (and its name,
		// for words) is asked for the rest when the first stream is opened.
		UpnpPlayer player;
		uint16_t port = kPort;             // where this computer waits for the player
		std::string send_as = "wav";       // "wav", or "l16" (bare samples of 16 bits, at 44.1 or 48 kHz)
		uint32_t highest_rate = 192000;    // nothing above it is sent (the player then gets it resampled)
		unsigned most_bits = 24;           // 16 or 24
		uint32_t most_from_dsd = 96000;    // DSD made into PCM: nothing above it, until the player has played more for a while
		// DSD as DSD: "auto" (where the player says it takes DSD files: as DSF, else as DSDIFF),
		// "dsf" or "dff" (that form only), "off" (never: DSD is converted to PCM for it).
		std::string dsd_as = "auto";
		uint32_t highest_dsd = 5644800;    // no DSD above this rate is sent as DSD (DSD128)
		std::string own_address;           // this computer's address for the player to come to; empty: found out
		bool only_here = false;            // wait for players on this computer alone (tests)
		// No WAV stream is longer than this, in bytes: its head can say 4 GiB at most, and a player
		// may take that at its word. A new one begins where a track ends in the last quarter of it,
		// or in the middle of a track.
		uint64_t longest_wav = 4000000000;
		int patience_ms = 12000;           // how long a player has to come for a stream before it is given up
		int filling_ms = 30000;            // how long a player that has come may fill up before its first sound, or get no further later
		int timeless_ms = 30000;           // how long one that gives no time of its own must have said it plays, and gone on taking music, to be believed
		int sure_ms = 30000;               // how long it must have played a kind of audio, by its own count, for a stop to be surely somebody's
		int gone_ms = 10000;               // a player that has answered nothing for so long while it should be playing is gone
		// How long one that says it plays may take nothing of what is there for it while its own place stands,
		// before it is sent another form (twice as long where it had begun to play: then the same again).
		int stands_ms = 8000;
		int names_ms = 8000;               // ... and one that has come for a stream and goes on naming another, before that name is passed over
		int starts_ms = 3500;              // how long one that is known to play this may load before its first sound; then it is sent it once more
		int soon_ms = 1500;                // ... and one that has begun what it was sent before within half of that
		int rests_ms = 3000;               // ... and how long one may be paused at the very beginning, which nobody asked for
		int wakes_ms = 1000;               // a no to an address it has not come for: the same once more after so long, twice and three times it
		std::shared_ptr<PlayerMemory> memory;      // what it has shown before, and shows now; none: not kept
		// Whether each track goes to it by itself, with its name and its length, which it shows: "each" (always), "joined"
		// (yes; but those that run on into each other go as one piece until the player has shown that it goes from
		// one to the next without a gap), "one" (never: one stream of everything).
		std::string tracks = "each";
		// The picture that goes with a track, for the player to show: what stands for it, asked when the player is
		// told of the track ("": none), and the picture itself as a JPEG, asked when the player comes for it, by any thread.
		std::function<std::string(const Coming&)> picture;
		std::function<std::vector<uint8_t>(const std::string&)> picture_bytes;
		// A player spoken to otherwise than by UPnP (Google Cast: cast.h), which carries out the
		// orders and answers in UPnP's words; none: the player's own UPnP.
		std::shared_ptr<PlayerTalk> talk;
		bool bare_too = true;              // bare samples are one of the forms (a Cast device takes none)
		std::string by;                    // how it is reached, for the path line ("Google Cast"); "": UPnP, not said
	};
	explicit UpnpOutput(Options options);
	~UpnpOutput() override;

	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override;
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void asked(bool waiting) override;
	void finish() override;
	bool finished() const override;
	bool needs_layout_update() const override;
	bool full() const override;
	void discard() override;
	void set_paused(bool paused) override;
	std::optional<bool> paused_there(std::string* words) override;
	double bytes_per_second() const override;
	uint64_t written_bytes() const override;
	uint64_t played_bytes() const override;
	DeviceCaps capabilities() const override;
	bool failed() const override;
	std::string last_error() const override;
	bool can_retry() const override;
	bool another_form() const override;
	bool same_again() const override;
	std::string moved() const override;
	bool set_gain(double linear) override;
	void begin_softly() override;
	OutputPath path() const override;
	Tracks tracks() const override;
	void comes_next(uint64_t at, const Coming& coming) override;

	// How much of what went out is kept to be given again, in bytes.
	static constexpr size_t kReplay = 16u << 20;

private:
	// What the player is given one address for: a track, several whose music runs on from one into the next, or
	// everything there is. One lies behind the other in the stream (`log_`), without a gap and without a seam.
	struct Part {
		std::string name;              // its address under the port, without the ending
		uint64_t start = 0;            // where its audio begins in the stream
		uint64_t said = 0;             // how much audio it says it has, in bytes (0: it does not say)
		uint64_t end = UINT64_MAX;     // where its audio ends in the stream, once that is known
		std::vector<uint8_t> head;     // what stands before the audio
		uint64_t lead = 0;             // so much of the track's audio lies before `start` for the player, which was told to jump there itself
		double base = 0;               // where in the track the first byte of its audio is for the player, in seconds
		bool ranged = false;           // the player was told that it may jump about in it
		bool song = false;             // it has a length of its own: `said` is what it really has, or a little more
		double zero = 0;               // where the player's count is at zero, in seconds of the stream
		uint64_t from = 0;             // ... and the place in the stream that is the first one behind the head for it (both: `start`, until it begins again)
		Coming about;
		std::string picture;           // the name of its picture under the port
		bool offered = false;          // the player was told of it while the one before was playing
		bool by_order = false;         // it is told to play it when the one before is over
		uint64_t sent = 0;             // how far it has gone out
		bool instead = false;          // it came for it in the middle of the one before, and let go of that
		bool came = false;             // it has come for it ...
		double came_at = -1;           // ... with so much of the stream heard, in seconds
	};
	void answer(net::Stream& connection, const HttpRequest& request);       // one player's fetch, on a thread of the door's
	void answer_picture(net::Stream& connection, const HttpRequest& request);
	Part make_part(const Coming* about, uint64_t start, uint64_t written_to) const;     // the mutex is held
	// A jump within the track it plays, for a player that takes what it is sent as a file: it is told to jump itself, and
	// comes for the audio from there; so it goes on showing the track's own time, and stays in its program for playing
	// (one that is stopped for a new address may leave that: a television went back to its other source).
	void take_place();                             // the new stream is the rest of the track it has, if it can be; the mutex is held
	void not_by_place();                           // ... after all it is an address of its own; the mutex is held
	void let_go_of_kept(std::unique_lock<std::mutex>& lock);      // nothing comes behind the jump, or a pause: it is told to stop; the mutex is held
	void forget_stream();                          // the mutex is held
	void next_part(const Coming& about);           // what is written from now on is another track; the mutex is held
	std::string address_of(const Part& part) const;           // the mutex is held
	std::string description_of(Part& part);        // ... for the player, with what it can show; the mutex is held
	bool takes_next() const;                       // the player is told of the next track ahead; the mutex is held
	bool offer_next();                             // tells it so, where one waits for that; on the watcher's thread
	// At the border between two tracks: whether the player has gone on to the next, or must be told to. True: the
	// watcher's look ends here (something was told or has failed).
	bool at_border(std::unique_lock<std::mutex>& lock, bool idle, const std::string& names, double time);
	void begin_looks(std::chrono::steady_clock::time_point now);       // what is watched begins anew; the mutex is held
	bool write_some(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort);
	void watch();                                  // asks the player where it is at, a thread
	// A new stream begins here at once (`new_stream`, with the mutex held) and the player is
	// told to play it a moment later (`announce`): after a jump, only once the listener has
	// stopped jumping, so that three quick presses of "next" are one order to the player.
	void new_stream(std::chrono::steady_clock::time_point tell_at);
	bool announce(std::string* error);             // `announcing_` was set by the caller; cleared here
	void end_stream(bool tell_player, bool jump = false);
	void stand(bool paused);                       // the place and the pace stand still, or go on; the mutex is held
	double left_at() const;                        // the mutex is held
	void done_there(bool paused);                  // somebody did that at the player itself; the mutex is held
	// The player fetches the stream from its beginning though it was in the middle of it: it was paused
	// or stopped there and set going again, and counts from zero. It gets the music from byte `at` on;
	// the mutex is held.
	void begins_again(uint64_t at, uint64_t fetch, std::chrono::steady_clock::time_point since);
	double fetched_seconds() const;                // of this stream, what a player has come for; the mutex is held
	double in_seconds(uint64_t place) const;       // a place in the stream as seconds of its audio; the mutex is held
	uint64_t paced_limit() const;                  // how far into the stream a player may have got by now; the mutex is held
	// One order to the player's part that plays. **One at a time**: the threads of this output
	// wait for each other here (players are small machines, and one that was asked several
	// things at once while its stream was being changed stopped answering altogether).
	UpnpAnswer tell(const std::string& action, std::vector<std::pair<std::string, std::string>> with = {{"InstanceID", "0"}}, int timeout_ms = 3000);
	std::string state_now(int timeout_ms, std::string* own_address = nullptr);      // "PLAYING", "STOPPED" ...; "": it does not answer
	void stop_player(bool goes_on = false);                            // tells it to stop, and waits until it has
	// (goes_on: it is told something new next, and one that is slow to stop is waited for)
	void fail(const std::string& why);
	std::vector<uint8_t> for_the_wire(const uint8_t* data, size_t bytes);
	double heard_seconds() const;                  // of this stream, as far as is known; the mutex is held
	bool played_out() const;                       // everything written before finish() has been heard; the mutex is held
	uint64_t goes_to(const Part& part) const;      // where its music ends in the stream, as far as the player can have it
	uint64_t for_the_player() const;               // how far the music goes that the player can have by now; the mutex is held
	void all_gone_out();                           // notes the end of the music once all of it has gone out; the mutex is held
	bool note_what_plays();                        // ... what the player has shown to play; true: that it plays this; the mutex is held
	void over_now();                               // from here on what the player has left of a stream it has all of is counted; the mutex is held
	std::string kind() const;                      // "audio/wav", "audio/L16;rate=44100;channels=2", "audio/x-dsf"
	std::string ending() const;                    // of the stream's name: ".wav", ".pcm", ".dsf", ".dff"
	std::vector<uint8_t> beginning(uint64_t audio) const;     // what stands before so many bytes of audio (0: it does not say how many)
	size_t wire_unit() const;                      // bytes that belong together on the wire: a frame, or a DSF block of all channels
	double frames_per_second() const;              // PCM: its rate; DSD: bytes of one channel a second
	// The forms of DSD stream this player may be sent at a rate, in the order to try them; with
	// `why` what to say if there is none. The mutex is held.
	std::vector<std::string> dsd_forms(uint32_t rate, std::string* why = nullptr) const;
	void learn_what_it_takes(bool once = false);   // asks the player which kinds of audio it takes, until it has said (`once`: or did not when it was asked before)
	std::string by() const;                        // " by Google Cast", for the path line
	void remember();                               // what it has shown goes into Options::memory; the mutex is held
	std::vector<SendWay> ways() const;             // the forms there are for this player, in the order to try them; the mutex is held
	SendWay way() const;                           // the one the next stream that is opened goes out in
	bool next_form();                              // the next form in which what goes out now would be another; the mutex is held
	void not_this(const std::string& what);        // it does not play what it was sent: it fails with that, and is opened again with the next form; the mutex is held
	void nothing_played();                         // ... and none is left: the next try begins where this one did; the mutex is held
	void let_go_of_old();                          // what went out of the stream long ago is not kept; the mutex is held
	std::string all_tried() const;                 // words for the listener when no form is left
	bool bare() const;                             // the samples go out without a header
	bool sized() const;                            // it has a length, as a file has one: the answer (and a WAV's head) say it
	uint64_t said_bytes() const;                   // how long the stream says it is, head and all
	std::string wav_name() const;                  // what a WAV is called to this player
	std::string dlna(bool ranges) const;                      // what DLNA calls its features: with the answer, and in the description
	uint32_t top_rate() const;
	unsigned top_bits() const;
	uint64_t longest() const;                      // how long this stream may get, in bytes: what its head can say
	bool holds(uint64_t bytes) const;              // the stream is a WAV of so many bytes or more; the mutex is held
	std::string what_goes_out() const;             // "WAV, 44.1 kHz, 16 bits"
	bool got_on() const;                           // the player has got somewhere in this stream, as far as can be told; the mutex is held
	bool plays_well() const;                       // the player has played what goes out now for a while; the mutex is held
	bool plays_surely() const;                     // ... for so long that it was surely heard; the mutex is held

	const Options options_;
	UpnpPlayer player_;                            // options_.player, described once its address alone was given
	std::shared_ptr<LanDoor> door_;                // where players come for their streams (lan_door.h)
	std::shared_ptr<void> at_the_door_, pictures_at_the_door_;       // for as long as this output answers there
	std::thread watcher_;
	std::atomic<bool> stop_{false};
	std::atomic<bool> asked_{false};               // something the listener asked waits for the thread in write()

	std::mutex talk_;                              // held while the player is asked or told something
	mutable std::mutex mutex_;
	mutable std::condition_variable changed_;
	AudioFormat fmt_;
	bool open_ = false, paused_ = false;
	unsigned wire_bits_ = 16;
	size_t wire_frame_ = 4;
	std::string own_address_;
	// The stream that is being fetched, or about to be.
	uint64_t stream_ = 0;                          // counts them: a fetch belongs to the one it began with
	bool live_ = false;                            // there is one: what is written goes into it
	bool told_ = false;                            // the player has been told to play it
	bool offering_ = false;                        // it is being told of the next track
	std::string old_name_;                         // a name it gives, that is not of this stream, though it came for this one; since then
	std::chrono::steady_clock::time_point old_since_;
	std::optional<std::chrono::steady_clock::time_point> there_since_;     // it says that it is paused, and has not begun
	bool announcing_ = false;                      // ... or is being told right now, by one of our threads
	std::chrono::steady_clock::time_point announce_at_;      // when it is to be told
	std::chrono::steady_clock::time_point jumped_at_;        // when the listener last jumped (discard)
	std::chrono::steady_clock::time_point next_ask_;         // when the player is next asked where it is
	// The pace it is given at: as fast as the music plays, from when a player first came for it,
	// with `kLead` seconds in hand (the pauses not counted).
	bool pace_started_ = false;
	double pace_seconds_ = 0;
	std::chrono::steady_clock::time_point pace_at_;
	bool ending_ = false;                          // nothing more will be put into it
	bool over_ = false;                            // a player has been given all the music in it: what comes now needs a new one
	std::chrono::steady_clock::time_point over_at_;
	double over_left_ = 0;                         // seconds the player still had to play then, as far as was known
	mutable bool played_all_ = false;              // ... and has played it out
	std::vector<Part> parts_;                      // the addresses it has: there is one at least while it is live
	size_t at_ = 0;                                // ... and which one the player plays
	std::optional<Coming> about_;                  // the track whose audio is being written, where whoever writes says so
	std::deque<std::pair<uint64_t, Coming>> borders_;       // those that come, and at which byte written
	std::string next_;                             // how the player goes from one to the next (`PlayerLearnt::next`)
	std::optional<bool> offers_next_;              // whether it offers that at all, once asked
	int next_refused_ = 0;                         // how often it said no to it
	std::string next_seen_;                        // how it went over to the track it plays now, until that is certain
	std::optional<std::chrono::steady_clock::time_point> border_since_;     // since when a track has been over that another one follows
	int went_early_ = 0;                           // looks running at which it played the next one long before its time ...
	double left_early_ = 0;                        // ... and where it had left this one then, in seconds as place_ counts them
	std::vector<std::pair<std::string, std::string>> pictures_;     // the pictures the player was told of last: their names, and what stands for them
	std::vector<uint8_t> log_;                     // the audio of the stream, from `log_from_` on
	uint64_t log_from_ = 0, sent_ = 0;             // places in the stream: where the log begins, and how far a player has got
	bool came_ = false;                            // a player has asked for it
	std::chrono::steady_clock::time_point began_;
	uint64_t in_stream_ = 0;                       // bytes of audio written into it, as the player handed them over
	uint64_t written_ = 0, before_ = 0;            // since open(): all in all, and before this stream
	// What the player says of itself.
	std::string state_;                            // "PLAYING", "STOPPED" ...
	PlayerPlace place_;                            // where it is in the stream (player_place.h) ...
	double from_ = 0;                              // ... from here on, in seconds of the stream (above 0 where it began again)
	// Its connections for this stream: numbered, how many it has, those before `oldest_` are to end; how far
	// the music had been heard when the last one was let go of (below 0: it was not); and when an
	// older one than the newest last took something.
	uint64_t fetches_ = 0, oldest_ = 0;
	// It takes what has a length as a file: it asked for "bytes=0-" at first; and whether it can be told to jump.
	bool as_file_ = false;
	std::optional<bool> offers_seek_;
	// What it still plays after a jump, until it is told of what comes now: its stream, whose connections wait open
	// meanwhile; the track; and whether it can jump about in that.
	struct Kept {
		uint64_t stream = 0;
		Part part;
		bool jumps = false;
		std::chrono::steady_clock::time_point at;
	};
	std::optional<Kept> kept_;
	// The last songs it was taken away from in the middle, where it takes them as files: what it had open for them waits a
	// while longer, and so does what it asks of them, for its reader may go on after its player has stopped. (Told "404" then,
	// a television put "file not supported" on its screen, and closed its player with the next song in it.)
	struct Ended {
		uint64_t stream = 0;
		std::string name;
		uint64_t whole = 0;                        // bytes, its beginning among them
		std::string type, features;
		std::chrono::steady_clock::time_point until;
	};
	std::deque<Ended> ended_;
	void leave_open(uint64_t stream, const Part& part);
	bool left_open(uint64_t stream) const;
	void stay(net::Stream& connection, const HttpRequest& request, const Ended& over, unsigned coming);
	// A connection the player reads from, counted while it holds it (made without the mutex; `gone` with it).
	struct Reader {
		UpnpOutput& out;
		bool here = true;
		explicit Reader(UpnpOutput& o) : out(o) {
			std::lock_guard lock(out.mutex_);
			++out.readers_;
		}
		void gone() {
			if (std::exchange(here, false)) --out.readers_, out.changed_.notify_all();
		}
		~Reader() {
			std::lock_guard lock(out.mutex_);
			gone();
		}
	};
	int readers_ = 0;                              // connections it has open, whatever for
	std::string over_way_;                         // `PlayerLearnt::over`
	bool straight_ = false;                        // it was told of this stream while it played, and has not got on in it yet
	std::chrono::steady_clock::time_point told_at_;           // when it was last told to play something
	bool not_begun_ = false;                       // ... which it has not begun yet
	double takes_ = 0;                             // the most seconds it took to begin something, of what it began
	std::optional<double> loaded_for_;             // after how many seconds it said that it plays what it was told last ...
	double loads_for_ = 0;                         // ... the most of those, of what it began
	int begun_ = 0;                                // how much it has begun
	std::string loaded_again_;                     // what it loaded for ever and was given once more, until it begins something
	bool same_again_ = false;                      // the failure is that: nothing to tell anybody of yet
	bool by_place_ = false;                        // this stream is the rest of the track it had: it is told to jump ...
	double jump_to_ = 0;                           // ... to this second of what it has
	std::chrono::steady_clock::time_point jumped_there_;      // ... and was told to then
	uint64_t wanted_ = 0;                          // it came for what lies a little beyond what there is yet: from here on
	std::chrono::steady_clock::time_point paused_at_;
	int fetching_ = 0;
	double let_go_at_ = -1;
	std::chrono::steady_clock::time_point let_go_when_;
	uint64_t let_go_sent_ = 0;                     // ... with so much of it sent (one that goes on taking has let go of nothing)
	int beyond_ = 0;                               // looks running at which it counted further than it had fetched
	std::chrono::steady_clock::time_point older_took_;
	// What was done at the player itself: not taken on by the player loop yet; whether it has been seen
	// at rest since the pause began; and when it was last told something here (what it says in the
	// moment after that may be about before).
	std::optional<bool> there_;
	std::string there_words_;
	bool rested_ = false;
	bool went_on_ = false;                         // it has counted on by some seconds in this stream: it plays it
	std::chrono::steady_clock::time_point ordered_at_;
	double reached_ = 0;                           // how far into the stream it was last seen playing, in seconds
	// For the case that it stops with music left (was it stopped there, or did it run out?): the last
	// look at which it had not stopped, what it then had fetched and not played, and what it mostly
	// had until then while it played this stream, in seconds; how long after that look it was first
	// seen stopped; and when a fetch last found nothing here to be sent.
	bool went_ = false;                            // it has been seen at this stream at all
	std::chrono::steady_clock::time_point went_at_;
	double in_hand_ = 0, usual_ = 0;
	double hands_ = 0;                             // all it had at the looks at which it played, added up ...
	int looks_ = 0;                                // ... and how many they were
	double stopped_within_ = -1;                   // below 0: it has not stopped
	std::chrono::steady_clock::time_point short_at_;
	uint64_t sent_seen_ = 0;                       // `sent_` at the last look
	double confirmed_seen_ = 0;                    // how far it had got then for certain (player_place.h)
	StallWatch stands_;                            // whether it takes music, or its own place moves, while it says it plays
	double time_ = -1;                             // the last time it gave in this stream
	uint64_t time_moves_ = 0;                      // ... and how often that was another than before
	std::string begun_again_;                      // what it stood still at last, and was given once more
	StallWatch moves_on_;                          // whether its sound goes on where some is to come ...
	uint64_t came_on_ = 0;                         // ... all it has got further by, and fetched while it said it played
	double sure_ = 0;                              // where it was then, in seconds as place_ counts them
	uint64_t got_ = 0;                             // how far into the stream the player's computer has it for certain (`sent_` counts what is on its way, or waits on this side)
	bool ours_ = false;                            // it has named this stream as what it plays
	bool left_ = false;                            // it was stopped there, or plays something else: not ours to stop any more
	// When it first named something else, of the answers since it last named this stream. An answer
	// that did not come, or names nothing, says nothing of what it plays: it is not this stream again.
	std::optional<std::chrono::steady_clock::time_point> other_since_;
	std::chrono::steady_clock::time_point answered_;     // when it last answered a question about its state
	std::chrono::steady_clock::time_point idle_since_;
	bool failed_ = false;
	std::string error_;
	// The form PCM goes out in, once one is set (it played before, or the first did not do); and what is not sent
	// because of what the player did not play: 1: nothing above 96 kHz; 2: nothing above 48 kHz and 16 bits.
	std::optional<SendWay> way_;
	SendWay sending_ = SendWay::Wav;               // ... and the one the stream that is open goes out in
	int limit_ = 0;
	// What was tried since something last played: in words, and which forms; and where that began, which is where
	// it begins again when nothing played (and the limit goes back to, if it was the form that made the difference).
	std::vector<std::string> tried_;
	std::vector<SendWay> tried_ways_;
	std::optional<SendWay> first_way_;
	int first_limit_ = 0;
	bool stood_ = false;                           // one of them was given up because it stood still, and might only have been slow ...
	bool patient_ = false;                         // ... so it is waited for longer
	std::optional<std::chrono::steady_clock::time_point> error_since_;      // since when it says that it cannot play this
	std::vector<std::string> well_;                // what it has played for a while, by its own word (`what_goes_out`): if that stops, it is not for what it is
	std::vector<std::string> surely_;              // what it has played for longer (`Options::sure_ms`), or to its end; in runs before this one too
	std::vector<std::pair<unsigned, uint64_t>> taken_;       // its connections and what each has taken, for what is written down
	std::string early_;                            // what it last stopped at early, for a reason nobody can tell
	bool hands_there_ = false;                     // it was set going again at its own controls: somebody uses them
	StallWatch rests_;                             // whether it is paused at the very beginning, which nobody asked for ...
	std::optional<std::chrono::steady_clock::time_point> rests_since_;      // ... and since when
	std::string moved_;                            // the failure was none: words for the listener (Output::moved)
	bool retry_ = false;                           // opened again, it may play
	bool another_ = false;                         // ... because it is sent another form then
	bool refused_ = false;                         // the player answered the last "play this" with a no ...
	int refused_code_ = 0;                         // ... and this number
	// DSD as DSD.
	bool asked_what_it_takes_ = false;
	bool asked_once_ = false;                      // ... or was asked, and did not say
	std::atomic<bool> silent_{false};             // it answered nothing to what it was asked or told last
	std::string form_;                             // of the DSD stream that is open: "dsf" or "dff"
	std::string proven_;                           // the form this player has played for a while
	std::vector<std::pair<std::string, uint32_t>> not_played_;       // forms at rates it turned out not to play
	bool ever_came_ = false;                       // the player has fetched something from this computer
	DsfBlocks blocks_;
	VolumeKernel volume_;
	std::unique_ptr<Dither> dither_;
	std::vector<double> doubles_;
	std::vector<int32_t> ints_;
};

}  // namespace arietta
