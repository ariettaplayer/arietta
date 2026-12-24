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
// Players differ in what they take and do not say it beforehand in a way that can be relied
// on: one refuses a stream of 96 kHz, another one without a length. So what is sent is made
// plainer when a player refuses it or falls silent on it (WAV as it is; then nothing above
// 48 kHz and 16 bits; then that as bare samples), the listener is told, and the music goes on.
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
#include <memory>
#include <mutex>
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
#include "engine/upnp.h"
#include "engine/volume.h"

namespace arietta {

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
		int filling_ms = 30000;            // how long a player that has come may fill up before its first sound
		int timeless_ms = 30000;           // how long one that gives no time of its own must have said it plays, and gone on taking music, to be believed
		int gone_ms = 10000;               // a player that has answered nothing for so long while it should be playing is gone
		// A player spoken to otherwise than by UPnP (Google Cast: cast.h), which carries out the
		// orders and answers in UPnP's words; none: the player's own UPnP.
		std::shared_ptr<PlayerTalk> talk;
		bool bare_too = true;              // bare samples are the plainest step (a Cast device takes none)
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
	std::string moved() const override;
	bool set_gain(double linear) override;
	void begin_softly() override;
	OutputPath path() const override;

	// How much of what went out is kept to be given again, in bytes.
	static constexpr size_t kReplay = 16u << 20;

private:
	void answer(net::Stream& connection, const HttpRequest& request);       // one player's fetch, on a thread of the door's
	void watch();                                  // asks the player where it is at, a thread
	// A new stream begins here at once (`new_stream`, with the mutex held) and the player is
	// told to play it a moment later (`announce`): after a jump, only once the listener has
	// stopped jumping, so that three quick presses of "next" are one order to the player.
	void new_stream(std::chrono::steady_clock::time_point tell_at);
	bool announce(std::string* error);             // `announcing_` was set by the caller; cleared here
	void end_stream(bool tell_player);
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
	void stop_player();                            // tells it to stop, and waits until it has
	void fail(const std::string& why);
	std::vector<uint8_t> for_the_wire(const uint8_t* data, size_t bytes);
	double heard_seconds() const;                  // of this stream, as far as is known; the mutex is held
	bool played_out() const;                       // everything written before finish() has been heard; the mutex is held
	void over_now();                               // from here on what the player has left of a stream it has all of is counted; the mutex is held
	std::string kind() const;                      // "audio/wav", "audio/L16;rate=44100;channels=2", "audio/x-dsf"
	std::string ending() const;                    // of the stream's name: ".wav", ".pcm", ".dsf", ".dff"
	std::vector<uint8_t> beginning() const;        // what stands before the audio in the stream
	size_t wire_unit() const;                      // bytes that belong together on the wire: a frame, or a DSF block of all channels
	double frames_per_second() const;              // PCM: its rate; DSD: bytes of one channel a second
	// The forms of DSD stream this player may be sent at a rate, in the order to try them; with
	// `why` what to say if there is none. The mutex is held.
	std::vector<std::string> dsd_forms(uint32_t rate, std::string* why = nullptr) const;
	void learn_what_it_takes();                    // asks the player once which kinds of audio it takes
	std::string by() const;                        // " by Google Cast", for the path line
	int most_plain() const;                        // how plain it may be made: 2 (bare samples), or 1 (48 kHz, 16 bits)
	bool bare() const;                             // the samples go out without a header
	uint32_t top_rate() const;
	unsigned top_bits() const;
	bool holds(uint64_t bytes) const;              // the stream is a WAV of so many bytes or more; the mutex is held
	std::string what_goes_out() const;             // "WAV, 44.1 kHz, 16 bits"
	bool plays_well() const;                       // the player has played what goes out now for a while; the mutex is held

	const Options options_;
	UpnpPlayer player_;                            // options_.player, described once its address alone was given
	std::shared_ptr<LanDoor> door_;                // where players come for their streams (lan_door.h)
	std::shared_ptr<void> at_the_door_;            // for as long as this output answers there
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
	bool announcing_ = false;                      // ... or is being told right now, by one of our threads
	std::chrono::steady_clock::time_point announce_at_;      // when it is to be told
	std::chrono::steady_clock::time_point jumped_at_;        // when the listener last jumped (discard)
	std::chrono::steady_clock::time_point next_ask_;         // when the player is next asked where it is
	size_t header_bytes_ = 0;                      // what stands before the audio in it
	// The pace it is given at: as fast as the music plays, from when a player first came for it,
	// with `kLead` seconds in hand (the pauses not counted).
	bool pace_started_ = false;
	double pace_seconds_ = 0;
	std::chrono::steady_clock::time_point pace_at_;
	bool ending_ = false;                          // nothing more will be put into it
	bool over_ = false;                            // a player has been given all of it, and its end: what comes now needs a new one
	std::chrono::steady_clock::time_point over_at_;
	double over_left_ = 0;                         // seconds the player still had to play then, as far as was known
	mutable bool played_all_ = false;              // ... and has played it out
	std::string name_;                             // its name under the port
	std::vector<uint8_t> log_;                     // what it holds, from `log_from_` on
	uint64_t log_from_ = 0, sent_ = 0;             // places in the stream: where the log begins, and how far a player has got
	bool came_ = false;                            // a player has asked for it
	std::chrono::steady_clock::time_point began_;
	uint64_t in_stream_ = 0;                       // bytes of audio written into it, as the player handed them over
	uint64_t written_ = 0, before_ = 0;            // since open(): all in all, and before this stream
	// What the player says of itself.
	std::string state_;                            // "PLAYING", "STOPPED" ...
	PlayerPlace place_;                            // where it is in the stream (player_place.h) ...
	double from_ = 0;                              // ... from here on, in seconds of the stream (above 0 where it began again)
	uint64_t shift_ = 0;                           // the same in bytes: what it calls byte N is byte N + this
	// Its connections for this stream: numbered, how many it has, those before `oldest_` are to end; how far
	// the music had been heard when the last one was let go of (below 0: it was not); and when an
	// older one than the newest last took something.
	uint64_t fetches_ = 0, oldest_ = 0;
	int fetching_ = 0;
	double let_go_at_ = -1;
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
	uint64_t got_ = 0;                             // how far into the stream the player's computer has it for certain (`sent_` counts what is on its way, or waits on this side)
	bool ours_ = false;                            // it has named this stream as what it plays
	bool left_ = false;                            // it was stopped there, or plays something else: not ours to stop any more
	std::chrono::steady_clock::time_point other_since_;      // since when it names something else
	std::chrono::steady_clock::time_point answered_;     // when it last answered a question about its state
	std::chrono::steady_clock::time_point idle_since_;
	std::chrono::steady_clock::time_point filling_since_;      // when it had come and enough to begin with, and had not begun
	bool failed_ = false;
	std::string error_;
	// Players differ in what they take, and say so only by refusing or by falling silent. What is
	// sent is made plainer step by step until one plays it: as the options say; then nothing
	// above 48 kHz and 16 bits; then that as bare samples.
	int plainer_ = 0;
	std::vector<std::string> well_;                // what it has played for a while, by its own word (`what_goes_out`): if that stops, it is not for what it is
	std::string moved_;                            // the failure was none: words for the listener (Output::moved)
	bool retry_ = false;                           // the failure was of that kind: opened again, a plainer way is tried
	bool refused_ = false;                         // the player answered the last "play this" with a no
	// DSD as DSD.
	bool asked_what_it_takes_ = false;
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
