// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/runs_on.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <filesystem>
#include <mutex>
#include <optional>
#include <system_error>
#include <vector>

#include "engine/cd_toc.h"
#include "engine/dsd_to_pcm.h"
#include "engine/processor.h"
#include "engine/radio.h"
#include "engine/server_track.h"

namespace arietta {

namespace {

constexpr double kLook = 0.1;          // seconds that are looked at on each side
constexpr double kPiece = 0.01;        // ... in pieces of so many
constexpr double kPause = 5.6e-4;      // a piece whose mean level is below this (-65 dBFS) is a pause

// The level of the quietest piece of the first (or the last) moment of a track; nothing: it cannot be told.
std::optional<double> quietest(Source& s, bool at_the_end) {
	const AudioFormat f = s.format();
	const double all = s.duration();
	if (f.kind == SampleKind::Coded || f.channels == 0 || all <= 0) return {};
	if (at_the_end && all > kLook && !s.seek(all - kLook)) return {};
	const double per_second = f.kind == SampleKind::DSD ? f.rate / 8.0 : f.rate;
	const size_t want = (size_t)(kLook * per_second) * f.frame_bytes();
	std::vector<uint8_t> bytes(at_the_end ? want * 4 : want);        // (the end of the file, wherever it is)
	size_t have = 0;
	while (have < bytes.size()) {
		const size_t n = s.read(bytes.data() + have, bytes.size() - have);
		if (n == 0) break;
		have += n;
	}
	bytes.resize(have);
	if (at_the_end && have > want) bytes.erase(bytes.begin(), bytes.begin() + (ptrdiff_t)((have - want) / f.frame_bytes() * f.frame_bytes()));
	if (bytes.empty()) return {};
	std::vector<double> samples;
	AudioFormat pcm = f;
	if (f.kind == SampleKind::DSD) {
		std::unique_ptr<Processor> made = make_dsd_to_pcm(f, 88200);
		if (!made) return {};
		std::vector<uint8_t> out;
		made->process(bytes.data(), bytes.size(), out);
		made->finish(out);
		pcm = made->output_format();
		pcm_to_doubles(pcm, out.data(), out.size(), samples);
	} else {
		pcm_to_doubles(pcm, bytes.data(), bytes.size(), samples);
	}
	const size_t piece = std::max<size_t>(1, (size_t)(kPiece * pcm.rate)) * pcm.channels;
	double least = -1;
	for (size_t from = 0; from + piece <= samples.size(); from += piece) {
		double sum = 0;
		for (size_t i = from; i < from + piece; ++i) sum += samples[i] * samples[i];
		const double level = std::sqrt(sum / (double)piece);
		if (least < 0 || level < least) least = level;
	}
	if (least < 0) return {};
	return least;
}

// Whether a second reader may look into it while it plays.
bool may_look(const TrackRef& ref) { return !is_cd_path(ref.path) && !is_stream_url(ref.path) && !is_server_path(ref.path); }

// What tells whether a file is still the one that was looked into.
struct Stamp {
	uintmax_t size = 0;
	std::filesystem::file_time_type time{};
	bool operator==(const Stamp&) const = default;
};
Stamp stamp_of(const TrackRef& ref) {
	Stamp s;
	std::error_code e;
	if (!may_look(ref)) return s;
	s.size = std::filesystem::file_size(ref.path, e);
	s.time = std::filesystem::last_write_time(ref.path, e);
	return s;
}

struct Known {
	TrackRef first, second;
	Stamp first_was, second_was;
	RunsOn found;
};
bool same(const TrackRef& a, const TrackRef& b) { return a.path == b.path && a.subtrack == b.subtrack && a.area == b.area && a.from == b.from && a.to == b.to; }

}  // namespace

RunsOn runs_on(const TrackRef& first, const TrackRef& second) {
	static std::mutex mutex;
	static std::deque<Known> known;
	const Stamp first_is = stamp_of(first), second_is = stamp_of(second);
	{
		std::lock_guard lock(mutex);
		for (const Known& k : known)
			if (same(k.first, first) && same(k.second, second) && k.first_was == first_is && k.second_was == second_is) return k.found;
	}
	RunsOn found;
	found.runs_on = true;
	if (!may_look(first) || !may_look(second)) return found;
	try {
		const std::unique_ptr<Source> next = open_source(second);
		found.seconds = next->duration();
		found.seconds_known = found.seconds > 0 && next->length_known();
		found.format = next->format();
		found.info = next->info();
		const std::optional<double> begins = quietest(*next, false);
		if (begins && *begins < kPause) {
			found.runs_on = false;
		} else {
			const std::unique_ptr<Source> before = open_source(first);
			const std::optional<double> ends = quietest(*before, true);
			if (ends && *ends < kPause) found.runs_on = false;
		}
	} catch (const std::exception&) {
		// (What is wrong with it is said when it is to be played.)
	}
	std::lock_guard lock(mutex);
	known.push_back({first, second, first_is, second_is, found});
	if (known.size() > 256) known.pop_front();
	return found;
}

}  // namespace arietta
