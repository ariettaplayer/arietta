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
	explicit StationSource(const std::string& url) : url_(url), times_(station_times()) {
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
		cushion_frames_ = std::max<uint64_t>(1, (uint64_t)(times_.cushion * format_.rate));
	}
	~StationSource() override { end_thread(); }

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	bool seek(double) override { return false; }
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
			ended_ = true;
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

	void run() {
		clock::time_point give_up = clock::now() + seconds(times_.answer);
		std::string why;
		bool ever = false;
		int tries = 0;
		double rest = 0.25;
		uint64_t damaged_before = 0;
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
					if (f.kind != SampleKind::PCM) {
						finish("the station sends " + f.describe() + ", which is not played from the network");
						return;
					}
					std::lock_guard lock(mutex_);
					format_ = f;
					codec_ = src->codec();
					duration_ = src->duration();
					const std::string headers = src->icy_headers();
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
				}
				changed_.notify_all();
				ever = true;
				tries = 0;
				rest = 0.25;
				why.clear();
				const size_t fb = f.frame_bytes();
				piece.resize(std::max<size_t>(1, (size_t)(f.rate / 20)) * fb);
				const uint64_t ahead = (uint64_t)(times_.ahead * f.rate);
				bool clean_end = false;
				for (;;) {
					{
						std::unique_lock lock(mutex_);
						changed_.wait(lock, [&] { return stop_ || (ring_.size() - head_) / fb < ahead; });
					}
					if (stop_) return;
					size_t n = 0;
					try {
						n = src->read_some(piece.data(), piece.size());
						if (n == 0) clean_end = true;
					} catch (const std::exception& e) {
						why = e.what();
					}
					if (n == 0) break;
					TrackInfo names;
					const bool renamed = names_now(*src, names);
					{
						std::lock_guard lock(mutex_);
						if (renamed) titles_.push_back({produced_, std::move(names)});
						ring_.insert(ring_.end(), piece.data(), piece.data() + n);
						produced_ += n / fb;
						damaged_ = damaged_before + src->damaged_frames();
					}
					changed_.notify_all();
				}
				damaged_before += src->damaged_frames();
				note(clean_end ? "the stream ended" : "the stream broke", why);
				if (stop_) return;
				// A file on a web server has an end; a station that ends its stream is reached again.
				if (clean_end && duration_ > 0) {
					finish({});
					return;
				}
				if (why.empty()) why = "it ended its stream";
				give_up = clock::now() + seconds(times_.back);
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
	double duration_ = 0;
	TrackInfo info_, base_;
	uint64_t cushion_frames_ = 1;
	// The thread's own.
	std::string said_;
	// Under the lock.
	bool started_ = false, ended_ = false;
	std::string error_;              // why it ended; empty: a file that has played to its end
	std::vector<uint8_t> ring_;      // decoded audio not yet handed out, from head_ on
	size_t head_ = 0;
	uint64_t produced_ = 0, handed_ = 0;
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

std::unique_ptr<Source> open_station(const std::string& url) {
	if (!is_stream_url(url)) throw SourceError("not an address of a station: " + url);
	return std::make_unique<StationSource>(url);
}

bool is_pls_file(std::string_view name) {
	const size_t dot = name.rfind('.');
	return dot != std::string_view::npos && lower(name.substr(dot)) == ".pls";
}

std::vector<StationEntry> parse_pls(std::string_view bytes) {
	const std::string text = text_to_utf8(bytes);
	std::map<long, StationEntry> by_number;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos) end = text.size();
		const std::string line = trimmed(std::string_view(text).substr(at, end - at));
		at = end + 1;
		const size_t eq = line.find('=');
		if (eq == std::string::npos) continue;
		const std::string key = lower(trimmed(std::string_view(line).substr(0, eq)));
		const std::string value = trimmed(std::string_view(line).substr(eq + 1));
		const auto numbered = [&](std::string_view word) -> long {
			if (key.rfind(word, 0) != 0 || key.size() == word.size()) return -1;
			size_t used = 0;
			const double n = parse_number(std::string_view(key).substr(word.size()), -1, &used);
			return used == key.size() - word.size() && n >= 0 && n < 1e6 ? (long)n : -1;
		};
		if (const long n = numbered("file"); n >= 0) by_number[n].url = value;
		else if (const long t = numbered("title"); t >= 0) by_number[t].title = value;
	}
	std::vector<StationEntry> out;
	for (auto& [n, e] : by_number)
		if (is_stream_url(e.url)) out.push_back(std::move(e));
	return out;
}

bool read_pls(const std::string& path, std::vector<StationEntry>& out, std::string* error) {
	out.clear();
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) {
		if (error) *error = "cannot read " + path;
		return false;
	}
	std::string all;
	char buffer[16384];
	size_t n;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && all.size() < (1u << 20)) all.append(buffer, n);
	std::fclose(f);
	out = parse_pls(all);
	return true;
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
