// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/radio.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "engine/ffmpeg_source.h"
#include "engine/numbers.h"
#include "engine/text_in.h"
#include "engine/version.h"

namespace arietta {

namespace {

using clock = std::chrono::steady_clock;

std::string lower(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return out;
}

std::string trimmed(std::string_view s) {
	size_t a = 0, b = s.size();
	while (a < b && (unsigned char)s[a] <= ' ') ++a;
	while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
	return std::string(s.substr(a, b - a));
}

constexpr uint64_t kMostAhead = 128 << 20;       // bytes: 30 s of CD audio are 5 MiB, of 192 kHz in eight channels 176

clock::duration seconds(double s) { return std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(s)); }

std::mutex times_mutex;
StationTimes times_now;

// ARIETTA_RADIO_DEBUG=1: what a station's reader does, on the terminal.
void note(const char* what, const std::string& detail = {}) {
	static const bool on = std::getenv("ARIETTA_RADIO_DEBUG") != nullptr;
	if (on) std::fprintf(stderr, "[radio] %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

// A station as a source: see radio.h for what it does and why.
class StationSource final : public Source {
public:
	StationSource(const std::string& url, bool song) : url_(url), song_(song), times_(station_times()) {
		network_.stop = &stop_;
		network_.user_agent = "Arietta/" + arietta_release();
		network_.timeout_ms = (int)std::lround(std::clamp(times_.answer, 1.0, 15.0) * 1000);
		thread_ = std::thread([this] { run(); });
		std::unique_lock lock(mutex_);
		// Whoever opens it may want something else meanwhile (the listener pressed "next" while
		// the station was being reached): then it is given up at once.
		while (!started_ && !ended_) {
			if (changed_.wait_for(lock, std::chrono::milliseconds(50), [this] { return started_ || ended_; })) break;
			if (opening_given_up()) {
				lock.unlock();
				end_thread();
				throw OpeningGivenUp("given up for something else");
			}
		}
		if (!started_) {
			const std::string why = error_;
			lock.unlock();
			end_thread();
			throw SourceError(why);
		}
		cushion_frames_ = std::max<uint64_t>(1, (uint64_t)(times_.cushion * format_.frame_rate()));
	}
	~StationSource() override { end_thread(); }

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	bool lossy() const override { return lossy_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	// A station cannot be jumped in; a file on a web server that takes ranges can (`seekable_`):
	// what was read ahead is dropped, and the thread reads on from the place.
	bool seek(double seconds) override {
		if (!seekable_) return false;
		{
			std::lock_guard lock(mutex_);
			if (over_) return false;
			ring_.clear();
			head_ = 0;
			produced_ = handed_ = 0;
			titles_.clear();
			seek_to_ = std::clamp(seconds, 0.0, duration_);
			at_ = seek_to_;
			++generation_;
			ended_ = false;
			error_.clear();
		}
		retitle_.reset();
		cushioned_ = told_ = false;
		dry_since_ = {};
		changed_.notify_all();
		return true;
	}
	uint64_t damaged_frames() const override {
		std::lock_guard lock(mutex_);
		return damaged_;
	}
	bool waiting() const override { return waiting_; }
	bool again() const override { return again_; }

	bool retitled(TrackInfo& info) override {
		if (!retitle_) return false;
		info = std::move(*retitle_);
		retitle_.reset();
		return true;
	}

	size_t read(uint8_t* dst, size_t max_bytes) override {
		const size_t fb = format_.frame_bytes();
		max_bytes -= max_bytes % fb;
		std::unique_lock lock(mutex_);
		const auto buffered = [&] { return (uint64_t)((ring_.size() - head_) / fb); };
		const auto enough = [&] { return ended_ || buffered() >= (cushioned_ ? 1 : cushion_frames_); };
		if (!enough()) changed_.wait_for(lock, std::chrono::milliseconds(50), enough);
		if (!enough() || buffered() == 0) {
			if (ended_ && buffered() == 0) {
				waiting_ = false;
				if (!error_.empty() && !told_) {
					told_ = true;
					throw SourceError(error_);
				}
				return 0;
			}
			// Nothing yet. After a dry second the cushion is waited for again.
			waiting_ = true;
			const clock::time_point now = clock::now();
			if (cushioned_) {
				if (dry_since_ == clock::time_point{}) dry_since_ = now;
				else if (now - dry_since_ >= seconds(times_.dry)) cushioned_ = false;
			}
			return 0;
		}
		cushioned_ = true;
		dry_since_ = {};
		waiting_ = false;
		const size_t n = (size_t)std::min<uint64_t>(max_bytes / fb, buffered()) * fb;
		std::memcpy(dst, ring_.data() + head_, n);
		head_ += n;
		handed_ += n / fb;
		if (head_ >= (1u << 20) && head_ * 2 >= ring_.size()) {
			ring_.erase(ring_.begin(), ring_.begin() + (std::ptrdiff_t)head_);
			head_ = 0;
		}
		// Names that begin within what was handed out now are the names from here on.
		while (!titles_.empty() && titles_.front().at <= handed_) {
			retitle_ = std::move(titles_.front().info);
			titles_.pop_front();
		}
		lock.unlock();
		changed_.notify_all();
		return n;
	}

private:
	struct Title {
		uint64_t at;               // the frame from which it holds
		TrackInfo info;
	};

	void end_thread() {
		stop_ = true;
		{
			std::lock_guard lock(mutex_);
		}
		changed_.notify_all();
		if (thread_.joinable()) thread_.join();
	}

	void finish(const std::string& why) {
		{
			std::lock_guard lock(mutex_);
			ended_ = over_ = true;
			error_ = why;
		}
		changed_.notify_all();
	}

	// The names of what plays, from what the station has said so far. True if they are new.
	bool names_now(const FfmpegSource& src, TrackInfo& info) {
		const std::string packet = src.icy_packet();
		const TrackInfo& tags = src.info();
		const std::string said = packet + '\0' + tags.title + '\0' + tags.artist;
		if (said == said_) return false;
		said_ = said;
		info = base_;
		StationSays says = parse_stream_title(packet);
		if (says.empty()) says = {tags.artist, tags.title};
		info.title = says.title;
		info.artist = says.artist;
		if (info.title.empty()) info.title = base_.album;
		return true;
	}

	// How a stream begins: so many bytes of one value (silence), and the first two seconds of what comes behind them. Two
	// that begin alike are the same file; silence alone tells nothing but by its length.
	struct Beginning {
		uint64_t quiet = 0;
		uint8_t still = 0;
		std::vector<uint8_t> sound;

		bool empty() const { return quiet == 0; }              // (its first byte is one of them always)
		// How many of these bytes go on with the silence.
		size_t still_quiet(const uint8_t* bytes, size_t n) const {
			return sound.empty() ? (size_t)(std::find_if(bytes, bytes + n, [&](uint8_t b) { return b != still; }) - bytes) : 0;
		}
		// (How many of them are silence still.)
		size_t add(const uint8_t* bytes, size_t n, size_t enough) {
			if (n > 0 && empty()) still = bytes[0];
			const size_t more = still_quiet(bytes, n);
			quiet += more;
			if (sound.size() < enough) sound.insert(sound.end(), bytes + more, bytes + more + std::min(n - more, enough - sound.size()));
			return more;
		}
	};

	// (What a thread throws and nobody catches ends the program: out of memory over a strange answer.)
	void run() {
		try {
			read_on();
		} catch (const std::exception& e) {
			finish(std::string("it can no longer be read (") + e.what() + ")");
		}
	}

	void read_on() {
		clock::time_point give_up = clock::now() + seconds(times_.answer);
		std::string why;
		bool ever = false;
		int tries = 0;
		double rest = 0.25;
		uint64_t damaged_before = 0;
		// A file sent without a word of its length ends as a station's stream does. What tells them apart: reached
		// again, it begins with the same sound (and says nothing a station says of itself).
		bool says_icy = false, ended_once = false;
		std::string ended_why;             // its audio changed its kind there: a file is played as far as that
		uint64_t broke_at = 0;             // frames the connection before gave before it broke off
		Beginning begins;
		uint64_t skip = 0;                 // frames to read and drop (a file that broke off, its server takes no ranges)
		std::vector<uint8_t> piece;
		while (!stop_) {
			std::unique_ptr<FfmpegSource> src;
			try {
				src = std::make_unique<FfmpegSource>(url_, &network_);
			} catch (const std::exception& e) {
				why = e.what();
				note("not reached", why);
			}
			if (stop_) return;
			++tries;
			if (src) {
				const AudioFormat f = src->format();
				if (!ever) {
					// PCM, or DSD (a DSF file on a server, read where FFmpeg hands DSD out as DSD).
					if (f.kind == SampleKind::Coded) {
						finish("it comes as " + f.describe() + ", which is not played from the network");
						return;
					}
					std::lock_guard lock(mutex_);
					format_ = f;
					codec_ = src->codec();
					lossy_ = src->lossy();
					duration_ = src->duration();
					seekable_ = src->can_seek();
					const std::string headers = src->icy_headers();
					says_icy = !headers.empty();
					base_.album = trimmed(text_to_utf8(icy_value(headers, "icy-name")));
					base_.genre = trimmed(text_to_utf8(icy_value(headers, "icy-genre")));
					names_now(*src, info_);
					started_ = true;
				} else if (f.kind != format_.kind || f.rate != format_.rate || f.channels != format_.channels || f.pcm != format_.pcm) {
					// A source keeps one format: this one ends after what it has, and the entry is
					// opened again as the station is now (the player's `again`).
					note("other audio", f.describe() + " instead of " + format_.describe());
					again_ = true;
					finish({});
					return;
				} else if (duration_ > 0) {
					// A file on a web server that broke off goes on where it was, not from its beginning.
					double from;
					{
						std::lock_guard lock(mutex_);
						from = at_ + (double)produced_ / format_.frame_rate();
					}
					skip = 0;
					if (from > 0 && !src->seek(from)) skip = (uint64_t)std::llround(from * format_.frame_rate());
					note("on from", std::to_string(from) + " s" + (skip ? " (read up to there)" : ""));
				}
				changed_.notify_all();
				const bool first_reached = !ever;
				ever = true;
				why.clear();
				const size_t fb = f.frame_bytes();
				piece.resize(std::max<size_t>(1, (size_t)(f.frame_rate() / 20)) * fb);
				// So many seconds, and so many bytes at most (but always more than is waited for before anything is heard).
				const uint64_t ahead = std::max((uint64_t)(2 * times_.cushion * f.frame_rate()) + 1, std::min((uint64_t)(times_.ahead * f.frame_rate()), kMostAhead / fb));
				bool clean_end = false;
				uint64_t got = 0;            // frames this connection gave
				const bool first_time = begins.empty();
				const size_t enough = (size_t)(2 * f.frame_rate()) * fb;
				bool comparing = ended_once && !says_icy && !begins.empty();
				Beginning again;             // of this one, while it is compared with the first
				std::vector<uint8_t> held;   // and what came meanwhile, behind its silence
				// (The silence is only counted, however long. Where it was no repeat, a minute of it at most is handed on,
				// and no more than there is room for: it was silent here meanwhile, waiting.) Under the lock.
				const auto all_held = [&] {
					const uint64_t most = std::min<uint64_t>(30 * enough, kMostAhead), taken = std::min<uint64_t>(most, ring_.size() - head_ + held.size());
					std::vector<uint8_t> all((size_t)(std::min(again.quiet, most - taken) / fb * fb + again.quiet % fb), again.still);
					all.insert(all.end(), held.begin(), held.end());
					return all;
				};
				const auto hand_on = [&](const uint8_t* bytes, size_t n) {
					ring_.insert(ring_.end(), bytes, bytes + n);
					produced_ += n / fb;
					got += n / fb;
				};
				bool at_end = false;         // a file that can be jumped in, read to its end: waits for a jump
				uint64_t generation;
				{
					std::lock_guard lock(mutex_);
					generation = generation_;
				}
				for (;;) {
					double jump = -1;
					{
						std::unique_lock lock(mutex_);
						changed_.wait(lock, [&] { return stop_ || seek_to_ >= 0 || (!at_end && (ring_.size() - head_) / fb < ahead); });
						if (stop_) return;
						if (seek_to_ >= 0) {
							jump = seek_to_;
							seek_to_ = -1;
							generation = generation_;
						}
					}
					if (jump >= 0) {
						at_end = false;
						skip = 0;
						if (!src->seek(jump)) {
							// Taken up as a connection that broke: opened again, and on from the place.
							why = "the server did not take a jump";
							break;
						}
						continue;
					}
					size_t n = 0;
					bool changes = false;
					try {
						n = src->read_some(piece.data(), piece.size());
						if (n == 0) clean_end = true;
					} catch (const AudioChanges& e) {
						why = e.what();
						changes = true;
					} catch (const std::exception& e) {
						why = e.what();
					}
					// A station is reached again and then is what it is now. A file is what it is: it ends there, and what
					// lies before can be jumped to, as from its end.
					if (changes && (duration_ > 0 || song_)) {
						if (!seekable_) {
							finish(why);
							return;
						}
						{
							std::lock_guard lock(mutex_);
							if (generation == generation_) {
								ended_ = at_end = true;
								error_ = why;
							}
						}
						why.clear();
						changed_.notify_all();
						continue;
					}
					// A file that ends more than a second short of the length it said broke off
					// (FFmpeg takes a connection that ends early for the end of the file), unless
					// nothing came at all since it was reached again (then the length was wrong). One that broke
					// off again before the place it had got to said nothing of that.
					if (n == 0 && clean_end && duration_ > 0 && (got > 0 || skip > 0)) {
						double reached;
						{
							std::lock_guard lock(mutex_);
							reached = at_ + (double)produced_ / format_.frame_rate();
						}
						if (reached < duration_ - 1.0) {
							clean_end = false;
							why = "the file ended early";
							break;
						}
					}
					if (n == 0 && clean_end && seekable_) {
						{
							std::lock_guard lock(mutex_);
							if (generation == generation_) {
								ended_ = true;
								error_.clear();
								at_end = true;
							}
						}
						changed_.notify_all();
						continue;
					}
					if (n == 0) {
						// (To where its audio changes its kind, reached again: the same as an end.)
						if (changes) ended_once = true, ended_why = why;
						if (!comparing) break;
						// All that came was the beginning: of a silent file all there is.
						if ((clean_end || changes) && again.quiet == begins.quiet && again.sound == begins.sound) {
							note("silent for as long: a file, and over");
							finish(ended_why);
							return;
						}
						std::lock_guard lock(mutex_);
						if (generation == generation_) held = all_held(), hand_on(held.data(), held.size());
						break;
					}
					// Read up to the place a connection that broke off had got to.
					size_t first = 0;
					if (skip > 0) {
						const uint64_t drop = std::min<uint64_t>(skip, n / fb);
						skip -= drop;
						first = (size_t)drop * fb;
						if (first == n) continue;
					}
					if (first_time && duration_ <= 0 && !says_icy) begins.add(piece.data(), n, enough);
					const uint8_t* give = piece.data() + first;
					size_t give_bytes = n - first;
					bool let_go = false;
					if (!comparing && !first_time && duration_ <= 0 && !says_icy) again.add(piece.data(), n, enough);
					if (comparing) {
						const size_t quiet = again.add(piece.data(), n, enough);
						held.insert(held.end(), piece.data() + quiet, piece.data() + n);
						const size_t same = std::min(again.sound.size(), begins.sound.size());
						const bool alike = again.still == begins.still && (again.sound.empty() ? again.quiet <= begins.quiet : again.quiet == begins.quiet && same > 0) &&
						                   std::equal(again.sound.begin(), again.sound.begin() + (ptrdiff_t)same, begins.sound.begin());
						if (alike && same > 0 && same == begins.sound.size()) {
							note("the same from its beginning: a file, and over");
							finish(ended_why);
							return;
						}
						if (alike) continue;
						comparing = false;
						let_go = true;
					}
					TrackInfo names;
					const bool renamed = names_now(*src, names);
					{
						std::lock_guard lock(mutex_);
						if (generation != generation_) continue;   // read before a jump: not heard
						if (let_go) {
							held = all_held();
							give = held.data();
							give_bytes = held.size();
						}
						if (renamed) titles_.push_back({produced_, std::move(names)});
						hand_on(give, give_bytes);
						damaged_ = damaged_before + src->damaged_frames();
					}
					changed_.notify_all();
				}
				damaged_before += src->damaged_frames();
				note(clean_end ? "the stream ended" : "the stream broke", why);
				if (stop_) return;
				// A file on a web server has an end; a station that ends its stream is reached again.
				if (clean_end && (duration_ > 0 || song_)) {
					finish({});
					return;
				}
				if (clean_end) ended_once = true, ended_why.clear();
				// A file that cannot be read beyond a place breaks off there each time, behind the same beginning.
				if (!clean_end && !first_time && !again.empty() && again.quiet == begins.quiet && again.sound == begins.sound &&
				    (got > broke_at ? got - broke_at : broke_at - got) < f.frame_rate()) {
					note("the same again to the same place: a file, and no more of it");
					finish(why);
					return;
				}
				broke_at = got;
				if (why.empty()) why = "it ended its stream";
				// It had come back where it gave a second of audio. One that takes the connection and breaks off at
				// once is as lost as before: the time it has goes on, and it is asked less and less often.
				if (first_reached || got >= f.frame_rate()) {
					give_up = clock::now() + seconds(times_.back);
					tries = 0;
					rest = 0.25;
				}
			}
			if (stop_) return;
			// At the start, three tries are enough to say that it cannot be reached.
			if (clock::now() >= give_up || (!ever && tries >= 3)) {
				finish(ever ? "the station stopped sending audio (" + why + ")" : "the station could not be reached (" + why + ")");
				return;
			}
			std::unique_lock lock(mutex_);
			const double left = std::chrono::duration<double>(give_up - clock::now()).count();
			changed_.wait_for(lock, seconds(std::max(0.0, std::min(rest, left))), [this] { return stop_.load(); });
			rest = std::min(rest * 2, 4.0);
		}
	}

	const std::string url_;
	const bool song_;
	const StationTimes times_;
	NetworkOptions network_;
	std::atomic<bool> stop_{false};
	std::thread thread_;
	mutable std::mutex mutex_;
	std::atomic<bool> again_{false};   // it came back with other audio: to be opened again
	std::condition_variable changed_;
	// Set once by the thread before `started_`, then only read.
	AudioFormat format_;
	std::string codec_;
	bool lossy_ = false;
	double duration_ = 0;
	bool seekable_ = false;
	TrackInfo info_, base_;
	uint64_t cushion_frames_ = 1;
	// The thread's own.
	std::string said_;
	// Under the lock.
	bool started_ = false, ended_ = false;
	bool over_ = false;              // the thread has ended with it: nothing more is read, wherever one jumps
	std::string error_;              // why it ended; empty: a file that has played to its end
	std::vector<uint8_t> ring_;      // decoded audio not yet handed out, from head_ on
	size_t head_ = 0;
	uint64_t produced_ = 0, handed_ = 0;
	double seek_to_ = -1;            // a jump asked for and not yet made
	double at_ = 0;                  // the file's second at the first frame produced since the last jump
	uint64_t generation_ = 0;        // one more at every jump
	std::deque<Title> titles_;
	uint64_t damaged_ = 0;
	// The reader's own (the player's thread).
	bool cushioned_ = false, told_ = false;
	std::atomic<bool> waiting_{false};
	clock::time_point dry_since_{};
	std::optional<TrackInfo> retitle_;
};

}  // namespace

bool is_stream_url(std::string_view path) {
	const auto starts = [&](std::string_view with) {
		if (path.size() < with.size()) return false;
		for (size_t i = 0; i < with.size(); ++i)
			if (std::tolower((unsigned char)path[i]) != with[i]) return false;
		return true;
	};
	return starts("http://") || starts("https://");
}

StationSays parse_stream_title(std::string_view packet) {
	StationSays out;
	const std::string folded = lower(packet);
	const size_t key = folded.find("streamtitle=");
	if (key == std::string::npos) return out;
	size_t from = key + 12;
	std::string value;
	if (from < packet.size() && (packet[from] == '\'' || packet[from] == '"')) {
		const char quote = packet[from++];
		// The value ends at its quote followed by ";" (a title may hold a quote of its own:
		// "Don't Stop"), or at the end.
		size_t end = from;
		for (;;) {
			end = packet.find(quote, end);
			if (end == std::string_view::npos || end + 1 >= packet.size() || packet[end + 1] == ';') break;
			++end;
		}
		value = std::string(packet.substr(from, end == std::string_view::npos ? std::string_view::npos : end - from));
	} else {
		const size_t end = packet.find(';', from);
		value = std::string(packet.substr(from, end == std::string_view::npos ? std::string_view::npos : end - from));
	}
	value = trimmed(text_to_utf8(value));
	if (value.empty()) return out;
	const size_t dash = value.find(" - ");
	if (dash == std::string::npos) {
		out.title = value;
	} else {
		out.artist = trimmed(value.substr(0, dash));
		out.title = trimmed(value.substr(dash + 3));
		if (out.title.empty()) std::swap(out.title, out.artist);
	}
	return out;
}

std::string icy_value(std::string_view headers, std::string_view name) {
	const std::string wanted = lower(name);
	size_t at = 0;
	while (at < headers.size()) {
		size_t end = headers.find('\n', at);
		if (end == std::string_view::npos) end = headers.size();
		const std::string_view line = headers.substr(at, end - at);
		at = end + 1;
		const size_t colon = line.find(':');
		if (colon == std::string_view::npos) continue;
		if (lower(trimmed(line.substr(0, colon))) == wanted) return trimmed(line.substr(colon + 1));
	}
	return {};
}

void set_station_times(const StationTimes& times) {
	std::lock_guard lock(times_mutex);
	times_now = times;
}

StationTimes station_times() {
	std::lock_guard lock(times_mutex);
	return times_now;
}

std::unique_ptr<Source> open_station(const std::string& url, bool song) {
	if (!is_stream_url(url)) throw SourceError("not an address of a station: " + url);
	return std::make_unique<StationSource>(url, song);
}

std::string station_name_of(std::string_view url) {
	size_t from = url.find("://");
	from = from == std::string_view::npos ? 0 : from + 3;
	size_t end = url.find_first_of("/?#", from);
	std::string host(url.substr(from, end == std::string_view::npos ? std::string_view::npos : end - from));
	// No name and password in what is shown ("user:secret@host").
	if (const size_t at = host.rfind('@'); at != std::string::npos) host = host.substr(at + 1);
	return host.empty() ? std::string(url) : host;
}

}  // namespace arietta
