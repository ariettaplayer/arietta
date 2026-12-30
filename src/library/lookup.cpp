// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/lookup.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <numeric>
#include <set>
#include <sstream>

#include "library/library.h"
#include "library/text.h"

namespace arietta {

namespace {

std::string quoted(const std::string& text) {
	std::string out = "\"";
	for (const char c : text) {
		if (c == '"' || c == '\\') out.push_back('\\');
		out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
	}
	return out + "\"";
}

// A name as words without capitals, accents and signs.
std::vector<std::string> words_of(const std::string& name) {
	std::string plain = fold(name);
	for (char& c : plain)
		if ((unsigned char)c < 0x80 && !std::isalnum((unsigned char)c)) c = ' ';
	std::vector<std::string> out;
	std::istringstream in(plain);
	for (std::string word; in >> word;) out.push_back(word);
	return out;
}

std::string joined(const std::vector<std::string>& words) {
	std::string out;
	for (const std::string& w : words) out += (out.empty() ? "" : " ") + w;
	return out;
}

// The tracks in the order of the record: by disc, then number, then as they came.
std::vector<int> in_order(const std::vector<LookupTrack>& tracks) {
	std::vector<int> order(tracks.size());
	std::iota(order.begin(), order.end(), 0);
	// Where a track has no number, the order they came in is all there is to go by.
	if (std::any_of(tracks.begin(), tracks.end(), [](const LookupTrack& t) { return t.number <= 0; })) return order;
	std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
		const LookupTrack& x = tracks[(size_t)a];
		const LookupTrack& y = tracks[(size_t)b];
		return x.disc != y.disc ? x.disc < y.disc : x.number < y.number;
	});
	return order;
}

int year_of(const std::string& date) {
	if (date.size() < 4 || !std::all_of(date.begin(), date.begin() + 4, [](unsigned char c) { return std::isdigit(c) != 0; })) return 0;
	return std::atoi(date.substr(0, 4).c_str());
}

}  // namespace

std::string lookup_question(const std::string& title, const std::string& artist) {
	std::string question = "release:" + quoted(title);
	// "Various Artists" is nobody in particular: asking for it finds editions by somebody of that name.
	if (!artist.empty() && !means_various_artists(artist)) question += " AND artist:" + quoted(artist);
	return question;
}

double names_alike(const std::string& one, const std::string& other) {
	const std::vector<std::string> a = words_of(one), b = words_of(other);
	if (a.empty() || b.empty()) return a.empty() && b.empty() ? 1.0 : 0.0;
	const std::string x = joined(a), y = joined(b);
	if (x == y) return 1.0;
	// One inside the other: "Kind of Blue" and "Kind of Blue (Legacy Edition)".
	if (x.find(y) != std::string::npos || y.find(x) != std::string::npos) return 0.8;
	const std::set<std::string> in_a(a.begin(), a.end()), in_b(b.begin(), b.end());
	size_t shared = 0;
	for (const std::string& w : in_a) shared += in_b.count(w);
	return 0.7 * (double)shared / (double)std::max(in_a.size(), in_b.size());
}

std::vector<int> lookup_pairs(const LookupAlbum& mine, const LookupRelease& theirs) {
	std::vector<int> pairs(mine.tracks.size(), -1);
	if (theirs.tracklist.empty()) return pairs;
	const std::vector<int> my_order = in_order(mine.tracks), their_order = in_order(theirs.tracklist);
	if (mine.tracks.size() == theirs.tracklist.size()) {
		// As many as the listener has: the first is the first.
		for (size_t i = 0; i < my_order.size(); ++i) pairs[(size_t)my_order[i]] = their_order[i];
		return pairs;
	}
	// Otherwise each of the listener's is the one of theirs it is most like: by its place where
	// the lengths agree, else by its title; none twice.
	std::vector<bool> taken(theirs.tracklist.size(), false);
	for (const int at : my_order) {
		const LookupTrack& m = mine.tracks[(size_t)at];
		int best = -1;
		double best_likeness = 0.55;
		for (size_t k = 0; k < theirs.tracklist.size(); ++k) {
			if (taken[k]) continue;
			const LookupTrack& t = theirs.tracklist[k];
			double likeness = names_alike(m.title, t.title);
			const bool same_place = m.number > 0 && m.number == t.number && m.disc == t.disc;
			const bool same_length = m.seconds > 0 && t.seconds > 0 && std::abs(m.seconds - t.seconds) <= 4;
			if (same_place && same_length) likeness = std::max(likeness, 0.9);
			else if (same_length) likeness += 0.1;
			if (likeness > best_likeness) {
				best_likeness = likeness;
				best = (int)k;
			}
		}
		if (best >= 0) {
			taken[(size_t)best] = true;
			pairs[(size_t)at] = best;
		}
	}
	return pairs;
}

LookupFit lookup_fit(const LookupAlbum& mine, const LookupRelease& theirs) {
	LookupFit fit;
	double score = 30 * names_alike(mine.title, theirs.title);
	score += mine.artist.empty() || means_various_artists(mine.artist) ? 10 : 20 * names_alike(mine.artist, theirs.artist);
	const int have = (int)mine.tracks.size();
	const int listed = !theirs.tracklist.empty() ? (int)theirs.tracklist.size() : theirs.tracks;
	if (listed > 0 && have > 0) {
		score += listed == have ? 25 : std::max(0, 25 - 6 * std::abs(listed - have));
		fit.listed = listed;
		fit.have = have;
		fit.words = std::to_string(listed) + (listed == 1 ? " track" : " tracks") + (listed == have ? ", as yours" : " (yours has " + std::to_string(have) + ")");
	}
	if (!theirs.tracklist.empty() && have > 0) {
		// The lengths, track for track: what no typing can get wrong.
		const std::vector<int> pairs = lookup_pairs(mine, theirs);
		double worst = 0, sum = 0;
		int compared = 0, paired = 0;
		for (size_t i = 0; i < pairs.size(); ++i) {
			if (pairs[i] < 0) continue;
			++paired;
			const double a = mine.tracks[i].seconds, b = theirs.tracklist[(size_t)pairs[i]].seconds;
			if (a <= 0 || b <= 0) continue;
			++compared;
			worst = std::max(worst, std::abs(a - b));
			sum += std::abs(a - b);
		}
		if (compared > 0) {
			const bool all = paired == have && listed == have;
			if (all && worst <= 3) score += 25;
			else if (all && worst <= 8) score += 15;
			else if (sum / compared <= 8) score += 8;
			else if (sum / compared > 20) score -= 10;
			const int shown = (int)std::ceil(worst);
			fit.seconds = std::max(1, shown);
			fit.close = worst <= 8;
			fit.words += std::string(fit.words.empty() ? "" : "; ") + (worst <= 8 ? "lengths within " : "lengths differ by up to ") + std::to_string(std::max(1, shown)) + (shown <= 1 ? " second" : " seconds");
		}
	} else {
		score += std::clamp(theirs.catalogue_score, 0, 100) / 10.0;
	}
	std::string format = theirs.format;
	for (char& c : format) c = (char)std::toupper((unsigned char)c);
	const bool sacd = format.find("SACD") != std::string::npos;
	if (mine.dsd == sacd) score += mine.dsd ? 5 : 1;
	if (!theirs.status.empty() && theirs.status != "Official") score -= 5;
	fit.score = (int)std::clamp(std::lround(score), 0L, 100L);
	return fit;
}

LookupRelease one_disc(const LookupRelease& edition, const std::string& disc_id, const LookupAlbum& mine) {
	LookupRelease out = edition;
	std::set<int> positions;
	for (const LookupTrack& t : edition.tracklist) positions.insert(t.disc);
	int chosen = 0;
	for (const LookupRelease::Disc& d : edition.disc_ids)
		if (!disc_id.empty() && std::find(d.disc_ids.begin(), d.disc_ids.end(), disc_id) != d.disc_ids.end()) {
			chosen = d.position;
			out.exact_disc = true;
			break;
		}
	if (chosen == 0) {
		// By its tracks: as many as the CD has, the lengths closest.
		double best = 1e18;
		for (const int p : positions) {
			LookupRelease only = edition;
			std::erase_if(only.tracklist, [&](const LookupTrack& t) { return t.disc != p; });
			const std::vector<int> pairs = lookup_pairs(mine, only);
			double off = std::abs((double)only.tracklist.size() - (double)mine.tracks.size()) * 1000;
			for (size_t i = 0; i < pairs.size(); ++i)
				off += pairs[i] < 0 ? 100 : std::abs(mine.tracks[i].seconds - only.tracklist[(size_t)pairs[i]].seconds);
			if (off < best) {
				best = off;
				chosen = p;
			}
		}
	}
	if (chosen == 0) return out;
	std::erase_if(out.tracklist, [&](const LookupTrack& t) { return t.disc != chosen; });
	for (LookupTrack& t : out.tracklist) t.disc = 1;
	out.tracks = (int)out.tracklist.size();
	out.disc = chosen;
	return out;
}

std::string genre_name(const std::string& as_listed) {
	std::string out = as_listed;
	bool begin = true;
	for (char& c : out) {
		if (begin && (unsigned char)c < 0x80) c = (char)std::toupper((unsigned char)c);
		begin = c == ' ' || c == '-' || c == '/' || c == '&';
	}
	return out;
}

LookupNames lookup_names(const LookupAlbum& mine, const LookupRelease& theirs) {
	LookupNames names;
	names.title = theirs.title;
	names.artist = !theirs.artist_names.empty() ? theirs.artist_names : theirs.artist;
	const int year = year_of(theirs.first_date) > 0 ? year_of(theirs.first_date) : year_of(theirs.date);
	if (year > 0) names.year = std::to_string(year);
	for (size_t i = 0; i < theirs.genres.size() && i < 2; ++i) names.genre += (names.genre.empty() ? "" : "; ") + genre_name(theirs.genres[i]);
	const std::vector<int> pairs = lookup_pairs(mine, theirs);
	names.tracks.resize(mine.tracks.size());
	for (size_t i = 0; i < pairs.size(); ++i) {
		if (pairs[i] < 0) continue;
		const LookupTrack& t = theirs.tracklist[(size_t)pairs[i]];
		names.tracks[i].found = true;
		names.tracks[i].number = t.number;
		names.tracks[i].title = t.title;
		names.tracks[i].artist = t.artist;
	}
	return names;
}

}  // namespace arietta
