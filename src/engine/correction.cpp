// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/correction.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <numbers>

#include "engine/path_text.h"
#include "engine/processor.h"
#include "engine/resampler.h"
#include "engine/source.h"

namespace arietta {

namespace {

// The highest point of a response's curve, as a factor. Looked for on four times as many
// frequencies as the response has points, so that a peak between two of them is not missed by much.
double highest_gain(const std::vector<double>& response) {
	const size_t size = std::max<size_t>(RealFft::power_of_two_from(response.size() * 4), 64);
	RealFft fft(size);
	std::vector<double> padded(size, 0.0), spectrum(2 * fft.bins());
	std::copy(response.begin(), response.end(), padded.begin());
	fft.forward(padded.data(), spectrum.data());
	double highest = 0;
	for (size_t k = 0; k < fft.bins(); ++k) highest = std::max(highest, std::hypot(spectrum[2 * k], spectrum[2 * k + 1]));
	return highest;
}

size_t loudest_point(const std::vector<double>& response) {
	size_t at = 0;
	double most = 0;
	for (size_t i = 0; i < response.size(); ++i)
		if (std::fabs(response[i]) > most) {
			most = std::fabs(response[i]);
			at = i;
		}
	return at;
}

std::string lower(std::string s) {
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

std::string stem_of(const std::string& path) {
	return std::filesystem::path(path).stem().generic_string();
}

// Which side a file's name says it is for: 0 left, 1 right, -1 if it does not say.
int side_of(const std::string& path) {
	const std::string stem = stem_of(path);
	std::string word;
	int side = -1;
	const auto judge = [&] {
		const std::string w = lower(word);
		if (w == "l" || w == "left") side = 0;
		if (w == "r" || w == "right") side = 1;
		word.clear();
	};
	for (const char c : stem) {
		if (std::isalnum((unsigned char)c)) word += c;
		else judge();
	}
	judge();
	// "filterL", "roomR": a capital letter at the end of a word that is otherwise not in capitals.
	if (side < 0 && stem.size() >= 2 && std::islower((unsigned char)stem[stem.size() - 2])) {
		if (stem.back() == 'L') side = 0;
		if (stem.back() == 'R') side = 1;
	}
	return side;
}

struct Piece {
	std::string path;
	uint32_t rate = 0;
	std::vector<std::vector<double>> channels;
};

bool read_piece(const std::string& path, Piece& piece, std::string& why) {
	const std::string name = std::filesystem::path(path).filename().generic_string();
	try {
		const std::unique_ptr<Source> source = open_source(TrackRef{path});
		const AudioFormat f = source->format();
		if (f.kind != SampleKind::PCM || f.channels == 0 || f.channels > kMaxChannels || f.rate == 0) {
			why = name + " is not audio a filter can be read from";
			return false;
		}
		// A filter is a second or so long; half a minute is the length of something else.
		const uint64_t limit = (uint64_t)f.rate * 30;
		piece.path = path;
		piece.rate = f.rate;
		piece.channels.assign(f.channels, {});
		std::vector<uint8_t> raw(256 * 1024 - (256 * 1024) % f.frame_bytes());
		std::vector<double> samples;
		for (;;) {
			const size_t n = source->read(raw.data(), raw.size());
			if (n == 0) break;
			const size_t count = pcm_to_doubles(f, raw.data(), n, samples);
			for (size_t i = 0; i < count; ++i) piece.channels[i % f.channels].push_back(samples[i]);
			if (piece.channels[0].size() > limit) {
				why = name + " is longer than thirty seconds: that is not a filter";
				return false;
			}
		}
		if (source->again()) {
			why = name + " changes its kind of audio in the middle: that is not a filter";
			return false;
		}
	} catch (const std::exception& e) {
		why = e.what();
		return false;
	}
	if (piece.channels[0].empty()) {
		why = name + " holds no audio";
		return false;
	}
	return true;
}

std::string khz(uint32_t rate) {
	char text[32];
	std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
	return text;
}

}  // namespace

const FilterSet* Correction::set_for(uint32_t rate) const {
	if (empty()) return nullptr;
	for (const FilterSet& s : sets)
		if (s.rate >= rate) return &s;          // made for it, or the nearest above
	return &sets.back();
}

std::shared_ptr<const Correction::Ready> Correction::ready(uint32_t rate) const {
	std::lock_guard lock(mutex_);
	if (const auto found = ready_.find(rate); found != ready_.end()) return found->second;
	const FilterSet* set = set_for(rate);
	if (!set || rate == 0) return nullptr;
	auto made = std::make_shared<Ready>();
	made->made_for = set->rate;
	std::vector<std::vector<double>> responses = set->responses;
	if (set->rate != rate) {
		// The same filter at another rate: its points are samples of a curve in time, and there are
		// more (or fewer) of them per second now, each standing for a shorter (or longer) time.
		const double scale = (double)set->rate / (double)rate;
		for (auto& r : responses) {
			Resampler resampler(1, set->rate, rate);
			if (!resampler.valid()) return ready_[rate] = nullptr;
			// The resampler's own filter reaches as far back as it reaches ahead: a response that
			// begins with its loudest point needs room in front of it for what comes of that (and
			// the same behind its end). The room in front becomes part of the filter's delay,
			// which is taken out again when it is played.
			const size_t room = resampler.taps_per_phase() / 2 + 2;
			std::vector<double> in(room + r.size() + room, 0.0);
			std::copy(r.begin(), r.end(), in.begin() + (ptrdiff_t)room);
			std::vector<double> out;
			resampler.process(in.data(), in.size(), out);
			resampler.finish(out);
			for (double& v : out) v *= scale;
			if (set->rate < rate) made->top_hz = resampler.stop_hz();
			// Brought down, the response gets the edge of the resampler's filter (from its pass to
			// the new half rate), which the music then gets too: the path line says so.
			else made->edge_hz = resampler.pass_hz();
			r = std::move(out);
		}
	}
	// The end of a response where nothing is left of it (180 dB below its loudest point: far less
	// than the last bit of what goes to a device) is left out. Many files are padded with it.
	double loudest = 0;
	size_t points = 0;
	for (const auto& r : responses)
		for (const double v : r) loudest = std::max(loudest, std::fabs(v));
	if (loudest == 0) return ready_[rate] = nullptr;
	for (const auto& r : responses) {
		size_t end = r.size();
		while (end > 1 && std::fabs(r[end - 1]) < loudest * 1e-9) --end;
		points = std::max(points, end);
	}
	for (auto& r : responses) r.resize(points, 0.0);
	// Played lower by what the highest point of any channel's curve needs (the same for all, so
	// that the balance between the channels stays).
	double highest = 0;
	for (const auto& r : responses) highest = std::max(highest, highest_gain(r));
	// (A hair above the line is the rounding of the file's numbers, not something raised.)
	if (highest > 1.0 + 1e-6) {
		made->lowered_db = -20.0 * std::log10(highest);
		for (auto& r : responses)
			for (double& v : r) v /= highest;
	}
	// The delay that is taken out again: where the response is at its loudest. With one per
	// channel, the earliest of them, so that what the filters do to the timing between the
	// channels stays as it was made.
	size_t delay = SIZE_MAX;
	// (Not of a channel that has nothing, or nothing but the noise of what it was measured with: that is at its loudest anywhere.)
	double most = 0;
	for (const auto& r : responses) most = std::max(most, std::fabs(r[loudest_point(r)]));
	for (const auto& r : responses)
		if (const size_t at = loudest_point(r); std::fabs(r[at]) > most * 1e-3) delay = std::min(delay, at);
	made->points = points;
	made->plan = ConvolverPlan::make(responses, delay);
	played_[rate] = std::move(responses);
	return ready_[rate] = made;
}

double Correction::response_db(double hz, uint32_t rate, uint32_t channel) const {
	if (!ready(rate)) return 0;
	std::lock_guard lock(mutex_);
	const auto& responses = played_[rate];
	if (responses.empty()) return 0;
	const auto& r = responses[responses.size() == 1 ? 0 : std::min<size_t>(channel, responses.size() - 1)];
	const double w = 2.0 * std::numbers::pi * hz / (double)rate;
	double re = 0, im = 0;
	for (size_t n = 0; n < r.size(); ++n) {
		re += r[n] * std::cos(w * (double)n);
		im -= r[n] * std::sin(w * (double)n);
	}
	return 20.0 * std::log10(std::max(std::hypot(re, im), 1e-300));
}

bool read_correction(const std::vector<std::string>& files, Correction& into, std::string* error) {
	const auto fail = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	if (files.empty()) return fail("no file was named");
	std::map<uint32_t, std::vector<Piece>> by_rate;
	for (const std::string& file : files) {
		Piece piece;
		std::string why;
		if (!read_piece(file, piece, why)) return fail(why);
		by_rate[piece.rate].push_back(std::move(piece));
	}
	into.sets.clear();
	for (auto& [rate, pieces] : by_rate) {
		FilterSet set;
		set.rate = rate;
		if (pieces.size() == 1) {
			set.responses = std::move(pieces[0].channels);
		} else {
			for (const Piece& p : pieces)
				if (p.channels.size() != 1)
					return fail("several of the files are for " + khz(rate) + " and " + std::filesystem::path(p.path).filename().generic_string() +
					            " holds more than one channel: it cannot be told which filter is for which channel");
			std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return lower(stem_of(a.path)) < lower(stem_of(b.path)); });
			if (pieces.size() == 2 && side_of(pieces[0].path) == 1 && side_of(pieces[1].path) == 0) std::swap(pieces[0], pieces[1]);
			for (Piece& p : pieces) set.responses.push_back(std::move(p.channels[0]));
		}
		size_t longest = 0;
		bool sound = false;
		for (const auto& r : set.responses) {
			longest = std::max(longest, r.size());
			for (const double v : r) sound = sound || v != 0.0;
		}
		if (!sound) return fail("the files for " + khz(rate) + " hold only silence");
		for (auto& r : set.responses) r.resize(longest, 0.0);
		into.sets.push_back(std::move(set));
	}
	for (const FilterSet& s : into.sets)
		if (s.responses.size() != into.sets.front().responses.size())
			return fail("the files for " + khz(s.rate) + " hold filters for " + std::to_string(s.responses.size()) + " channel(s), those for " + khz(into.sets.front().rate) + " for " +
			            std::to_string(into.sets.front().responses.size()) + ": they do not belong together");
	if (into.name.empty()) {
		// What the names of the files have in common, or the name of their folder.
		std::string common = stem_of(files.front());
		for (const std::string& f : files) {
			const std::string stem = stem_of(f);
			size_t same = 0;
			while (same < common.size() && same < stem.size() && common[same] == stem[same]) ++same;
			common.resize(same);
		}
		if (files.size() > 1)
			while (!common.empty() && !std::isalnum((unsigned char)common.back()) && (unsigned char)common.back() < 0x80) common.pop_back();
		if (common.size() < 3) common = std::filesystem::path(files.front()).parent_path().filename().generic_string();
		into.name = common;
	}
	return true;
}

std::vector<std::string> correction_files_in(const std::string& folder) {
	std::vector<std::string> files;
	std::error_code ec;
	for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
		std::string text;
		if (!entry.is_regular_file(ec) || !listed_name(entry.path(), text)) continue;
		const std::string ext = lower(entry.path().extension().generic_string());
		if (ext == ".wav" || ext == ".flac" || ext == ".w64" || ext == ".aiff" || ext == ".aif" || ext == ".wv") files.push_back(entry.path().generic_string());
	}
	std::sort(files.begin(), files.end());
	return files;
}

}  // namespace arietta
