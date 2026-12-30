// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Keeps a picture from flashing. Most music never makes it flash much: something always sounds on. But sound that goes off
// and on again several times a second takes a picture that follows it closely with it, and more than three flashes a second over
// a quarter of what is in the middle of the eye can give people with photosensitive epilepsy a seizure (WCAG 2.2).
// Whether it is enough is measured on the pictures themselves (tests/flash_check.h, tools/flash_films.py).
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

// A forecast, for what can be kept lit (bars, strings, lights) or drawn darker as it passes by (the spectrogram): it says here, frame by frame,
// how bright each part of it would be if it only followed the sound, and hears whether it had better hold back now, from just before
// it would flash too much. So it falls slowly, or is darker, where it would otherwise have to stand still (FlashGate).
class FlashLimit {
public:
	enum How {
		Keeps,         // what is lit can be kept from going out, no more
		Flares,        // the same, and by itself it lights up less than three times in a second
		Passes,        // it passes by: one part of the screen has now what another had a moment ago
	};
	// The picture in `across` times `down` parts. `covers`: how much of a part is lit where it is.
	FlashLimit(int across, int down, float covers = 1, How how = Keeps) : across_(across), down_(down), covers_(covers), how_(how), parts_(size_t(across * down)) {
		// (A third of the width and four ninths of the height, on a screen that it fills.)
		wide_ = std::max(1, int(std::lround(across / 3.))), high_ = std::max(1, int(std::lround(down * 4 / 9.)));
		fields_.resize(size_t((across_ - wide_ + 1) * (down_ - high_ + 1)));
	}
	// `at`: the moment, in seconds; `light`: each part's relative luminance, row by row.
	bool holds(double at, const std::vector<float>& light) {
		if (at < before_) clear();                       // (another piece of music)
		for (size_t i = 0; i < parts_.size() && i < light.size(); ++i) parts_[i].follow(at, light[i]);
		// (Seven turns are half a flash too many.)
		const auto often = sums([&](const Part& p) { return !p.at_rest() && at - p.turns[0] < 1; });
		const auto rises = sums([&](const Part& p) { return at - p.rose < kAtOnce; });
		const auto falls = sums([&](const Part& p) { return at - p.fell < kAtOnce; });
		const auto turns = sums([&](const Part& p) { return at - std::max(p.rose, p.fell) < kAtOnce; });
		size_t n = 0;
		for (int y = 0; y + high_ <= down_; ++y)
			for (int x = 0; x + wide_ <= across_; ++x) {
				// (Other parts each time are flashes too.)
				Field& f = fields_[n++];
				const float up = part(rises, x, y), down = part(falls, x, y);
				f.up.follow(at, up);
				f.down.follow(at, down);
				f.either.follow(at, part(turns, x, y));
				const float many = part(often, x, y);
				f.many = how_ != Passes ? many : f.many + (many - f.many) * float(std::clamp(at - before_, 0.0, 1.0));
				if (f.many > (how_ == Passes ? 0.2f : 0.24f) || many > kMost) until_ = std::max(until_, at + kLonger);
				if (how_ != Passes) until_ = std::max(until_, too_often(at, f, down));
			}
		before_ = at;
		return at < until_;
	}
	// Whether there have been six already: nothing should light up now that need not (by changing its place).
	bool nearly(double at) const { return at < nearly_; }
	// How tall the picture is, for its width: a field is a third of the width across and a quarter of the width high.
	void shape(double tall) {
		const int high = std::clamp(int(std::lround(down_ * 0.25 / tall)), 1, down_);
		if (high == high_) return;
		high_ = high;
		fields_.assign(size_t((across_ - wide_ + 1) * (down_ - high_ + 1)), Field{});
	}
	void clear() {
		std::fill(parts_.begin(), parts_.end(), Part{});
		std::fill(fields_.begin(), fields_.end(), Field{});
		until_ = nearly_ = -1, before_ = -9;
	}

private:
	// (Of a field, and of the most light. Just short of the limit.)
	static constexpr float kMuch = 0.25f, kMost = 0.55f, kSome = 0.1f, kChange = 0.1f;
	static constexpr double kAtOnce = 0.06, kLonger = 0.25;      // (seconds)
	struct Part {
		float low = 0, high = 0;
		bool lit = false;
		double rose = -9, fell = -9, before = -9, bright = 0.5;  // (bright: how much of the last half second or so)
		std::array<double, 7> turns{-9, -9, -9, -9, -9, -9, -9};  // the oldest first
		void follow(double at, float v) {
			low = std::min(low, v), high = std::max(high, v);
			if (lit ? high - v >= kChange && v < 0.8f : v - low >= kChange && low < 0.8f) {
				lit = !lit, low = high = v;
				(lit ? rose : fell) = at;
				std::rotate(turns.begin(), turns.begin() + 1, turns.end());
				turns.back() = at;
			}
			bright += (lit - bright) * std::clamp((at - before) / 0.45, 0.0, 1.0);
			before = at;
		}
		// Whether it is now what it mostly is: a thin line that wanders lies on a part of the picture for a moment only.
		bool at_rest() const { return (lit ? bright : 1 - bright) > 0.65; }
	};
	struct Way {
		bool on = false;
		std::array<double, 6> began{-9, -9, -9, -9, -9, -9};     // the oldest first
		double ago(int n) const { return began[began.size() - 1 - size_t(n)]; }
		void follow(double at, float much) {
			if (much > kMuch && !on) on = true, std::rotate(began.begin(), began.begin() + 1, began.end()), began.back() = at;
			else if (much < kMuch / 2) on = false;
		}
	};
	struct Field { Way up, down, either; float many = 0; };
	// Until when to hold back, if this is the moment to: the sixth turn within a second begins, or a later one, and only a little of the
	// picture has gone with it yet. It is kept lit then and does not go out, and there is no seventh, which would be half a flash too many.
	double too_often(double at, const Field& f, float down) {
		std::array<double, 12> t;
		std::merge(f.up.began.begin(), f.up.began.end(), f.down.began.begin(), f.down.began.end(), t.begin());
		const int most = how_ == Flares ? 6 : 5;
		const double second = how_ == Flares ? 1.07 : 1;            // (a little more: three times in one is where it mostly is)
		double until = -1;
		const bool all = f.down.ago(0) == at;                         // (it went at once, and is one of them)
		const bool both = at - f.up.ago(1) < 1 && at - f.down.ago(1) < 1;
		if (both && at - t[6] < 1) nearly_ = at + 0.05;
		if (both && (all || !f.down.on) && down > kSome) {
			const double first = t[size_t(12 - most - all)];
			if (at - first < second) until = std::max(first + 1, at + kLonger);
		}
		// What rises in one part while it falls in the next is one turn of both. (Some of it has to be what can be held back.)
		if (how_ != Flares && f.either.on && down > kSome / 2) {
			const bool it = f.either.ago(0) == at;
			const double first = f.either.ago(most - 1 + it);
			if (it && at - first < second) until = std::max({until, first + 1, at + kLonger});
		}
		return until;
	}
	template <typename F> std::vector<int> sums(const F& counts) const {
		std::vector<int> s(size_t((across_ + 1) * (down_ + 1)), 0);
		const size_t row = size_t(across_ + 1);
		for (size_t y = 0; y < size_t(down_); ++y)
			for (size_t x = 0; x < size_t(across_); ++x)
				s[(y + 1) * row + x + 1] = int(counts(parts_[y * size_t(across_) + x])) + s[y * row + x + 1] + s[(y + 1) * row + x] - s[y * row + x];
		return s;
	}
	float part(const std::vector<int>& s, int x, int y) const {
		const size_t row = size_t(across_ + 1), a = size_t(y) * row + size_t(x), b = a + size_t(high_) * row, w = size_t(wide_);
		return covers_ * float(s[b + w] - s[b] - s[a + w] + s[a]) / float(wide_ * high_);
	}

	int across_, down_, wide_, high_;
	float covers_;
	How how_;
	std::vector<Part> parts_;
	std::vector<Field> fields_;
	double until_ = -1, nearly_ = -1, before_ = -9;
};

// The last word. It counts what was shown, by the clock on the wall, just as the meter does (read there what each count is), and
// lets nothing pass that would be a flash too many: the picture stands as it is until there is room for it again, a second after the
// first of them at the latest. Something that stands does not flash, so this holds whatever comes and whenever, as far as
// `light` is what is seen. With music that is a frame or two now and then.
class FlashGate {
public:
	// How much is kept free of what WCAG allows, for what `light` does not know of the picture: next to nothing, or a flash a second.
	// As much as music leaves: with much of it the oscilloscope stands for 2 % of the frames at the most, the bars would for 15.
	enum Room { Little, Much };
	// `covers`: how much of each part what lights up there covers.
	FlashGate(int across, int down, Room room, float covers = 1) : across_(across), down_(down), covers_(covers), most_(room == Much ? 2 : 3),
		parts_(size_t(across * down)), would_(parts_) {
		shape(9 / 16.);
	}
	// How tall the picture is, for its width. (A field is a third of the width of the screen that it fills, and a quarter of that high.)
	void shape(double tall) { field(1 / 3., 0.25 / tall); }
	// How large a field is where the picture is only a part of the screen: of the width and of the height that these parts cover.
	void field(double wide, double high) {
		const int w = std::clamp(int(std::lround(across_ * wide)), 1, across_), h = std::clamp(int(std::lround(down_ * high)), 1, down_);
		whole_ = float(w * h) * float(std::max(1.0, wide)) * float(std::max(1.0, high));
		if (w == wide_ && h == high_) return;
		wide_ = w, high_ = h, skip_ = std::max(1, wide_ / 40);
		fields_.assign(size_t(((across_ - wide_) / skip_ + 1) * (down_ - high_ + 1)), Field{});
	}
	// This came up by itself, at that time: from here on it is asked.
	void begins(double at, const std::vector<float>& light) { shown_ = false, lets(at, light); }
	// Whether this may be shown now (seconds): how bright each part is. If not, what was shown last has to stay.
	bool lets(double now, const std::vector<float>& light) {
		const int at = int(std::llround(now * 1000)), slot = int(std::llround(now * 60));
		if (!shown_ || at < at_) {
			// (That it comes up at all is a change too. What was there before is not known: it was dark, or it went dark where nothing is lit now.)
			std::fill(parts_.begin(), parts_.end(), Part{});
			for (size_t i = 0; i < parts_.size(); ++i)
				if (parts_[i].low = parts_[i].high = light[i]; light[i] >= kChange) parts_[i].turned(at, 1, light[i]);
			for (Field& f : fields_) {
				f = Field{};
				for (const int w : {Up, Down, Any, Begin}) f.ways[size_t(w)].begins(at), f.ways[size_t(w)].on = w != Down;
			}
			slot_ = slot, counted_ = at, shown_ = true;
		}
		at_ = at;
		const int passed = std::clamp(slot - slot_, 0, 63);
		slot_ = slot;
		bool turns = false;
		for (size_t i = 0; i < parts_.size(); ++i) {
			Part& p = parts_[i];
			p.lit = p.lit << passed | (p.going > 0 ? (uint64_t(1) << passed) - 1 : 0);
			turns |= p.turn(light[i]) != 0;
		}
		stands_ = turns && !count(light);
		if (!turns)
			for (size_t i = 0; i < parts_.size(); ++i) parts_[i].low = std::min(parts_[i].low, light[i]), parts_[i].high = std::max(parts_[i].high, light[i]);
		return !stands_;
	}
	// Whether it did not the last time.
	bool stands() const { return stands_; }

private:
	// Of a field: the meter says over a quarter (here is some room for what `light` does not know), and that it is over again below an eighth.
	// Amid flashes that come more often than allowed, each part for itself: a quarter too, and this misses more of it (a narrow band between two rows).
	static constexpr float kMuch = 0.22f, kLittle = 0.135f, kMany = 0.2f, kChange = 0.1f;
	// Milliseconds: the meter has a second (here a little more or less, whichever counts more), four frames and one.
	static constexpr int kSecond = 1010, kLess = 990, kTogether = 55, kFrame = 17, kLong = -100000;
	struct Part {
		float low = 0, high = 0;
		int going = 0, rose = kLong, fell = kLong, begun = kLong, ended = kLong;
		std::array<int, 7> turns{kLong, kLong, kLong, kLong, kLong, kLong, kLong};       // the oldest first
		uint64_t lit = 0;                                        // sixtieth by sixtieth of a second, the last in the lowest bit
		int turn(float v) const {
			return going <= 0 && v - std::min(low, v) >= kChange && low < 0.8f ? 1 : going >= 0 && std::max(high, v) - v >= kChange && v < 0.8f ? -1 : 0;
		}
		void turned(int now, int way, float v) {
			(begun > ended && now - std::max(rose, fell) < kLess ? ended : begun) = now;
			(way > 0 ? rose : fell) = now;
			std::rotate(turns.begin(), turns.begin() + 1, turns.end());
			turns.back() = now;
			going = way, low = high = v;
			lit = (lit & ~uint64_t(1)) | uint64_t(way > 0);
		}
		// In the middle of flashes that come too often: seven turns within the second, and not now what it mostly is.
		bool amid(int now) const {
			const int n = std::popcount(lit << 4);
			return now - turns[0] < kSecond && (going > 0 ? n : 60 - n) <= 37;
		}
	};
	struct Way {
		bool on = false;
		int began = kLong;
		// The latest that each can have begun as the meter has it, where it took a little longer to be a quarter. The oldest first.
		std::array<int, 8> until{kLong, kLong, kLong, kLong, kLong, kLong, kLong, kLong};
		int lately(int now, int second = kSecond) const { return int(std::count_if(until.begin(), until.end(), [&](int t) { return now - t < second; })); }
		void begins(int now) { std::rotate(until.begin(), until.begin() + 1, until.end()), until.back() = began = now; }
	};
	enum { Up, Down, Any, Begin, End, kWays };
	struct Field { std::array<Way, kWays> ways; Way both; };             // (both: it began to begin and to end, all of it one way)

	// Which of these a part did just now, each in twenty-five bits of its own: so all are added up at once.
	__extension__ typedef unsigned __int128 Sum;
	static constexpr int kBits = 25;
	static Sum did(const Part& p, int since) {
		const auto just = [&](int t, int way) { return Sum(t > since) << kBits * way; };
		return just(p.rose, Up) + just(p.fell, Down) + just(std::max(p.rose, p.fell), Any) + just(p.begun, Begin) + just(p.ended, End);
	}
	// Whether it is within the limit with this; if it is, it is counted as shown.
	bool count(const std::vector<float>& light) {
		// (At once is within four of the meter's frames, sixty in a second, each with what came since the last: however many are drawn.)
		const int now = at_, last = int(std::ceil(now * 0.06 - 0.02)) - 4;
		const auto after = [](int frame) { return int(std::floor(frame / 0.06 + 0.4)); };
		const int since = after(last), earlier = after(last - 1);
		const size_t row = size_t(across_ + 1);
		for (auto* s : {&before_, &after_, &amid_}) s->assign(row * size_t(down_ + 1), 0);
		for (size_t y = 0, i = 0; y < size_t(down_); ++y)
			for (size_t x = 0; x < size_t(across_); ++x, ++i) {
				Part& p = would_[i] = parts_[i];
				const auto add = [&](std::vector<Sum>& s, Sum v) { s[(y + 1) * row + x + 1] = v + s[y * row + x + 1] + s[(y + 1) * row + x] - s[y * row + x]; };
				add(before_, did(p, earlier));
				if (const int way = p.turn(light[i])) p.turned(now, way, light[i]);
				else p.low = std::min(p.low, light[i]), p.high = std::max(p.high, light[i]);
				add(after_, did(p, since));
				add(amid_, Sum(p.amid(now)));
			}
		const bool rested = now - counted_ > kTogether + kFrame;
		for (const bool keep : {false, true}) {
			size_t n = 0;
			for (int y = 0; y + high_ <= down_; ++y)
				for (int x = 0; x + wide_ <= across_; x += skip_) {
					Field& is = fields_[n++];
					const Sum was = sum(before_, x, y), just = sum(after_, x, y);
					const auto part = [&](Sum v, int way) { return covers_ * float(uint32_t(v >> kBits * way) & ((1u << kBits) - 1)) / whole_; };
					if (!keep && part(sum(amid_, x, y), 0) > kMany) return false;
					bool more = false, other = false;
					std::array<bool, kWays> begins{}, ends{}, stays{};
					for (int w = 0; w < kWays; ++w) {
						const bool on = is.ways[size_t(w)].on;
						ends[size_t(w)] = on && (rested || part(was, w) < kLittle);
						const bool much = part(just, w) > kMuch;
						begins[size_t(w)] = (!on || ends[size_t(w)]) && much, stays[size_t(w)] = on && !ends[size_t(w)] && much;
						more |= begins[size_t(w)], other |= ends[size_t(w)] || stays[size_t(w)];
					}
					if (!more && !(keep && other)) continue;
					Field f = is;
					for (size_t w = 0; w < kWays; ++w) {
						if (ends[w]) f.ways[w].on = false;
						if (begins[w]) f.ways[w].on = true, f.ways[w].begins(now);
						if (stays[w]) f.ways[w].until.back() = now;
					}
					const auto of = [&](int w) { return f.ways[size_t(w)].lately(now); };
					const int begun = f.ways[Begin].began, ended = f.ways[End].began;
					if (more && std::max(begun, ended) == now && now - std::min(begun, ended) < kTogether && std::min(part(just, Up), part(just, Down)) < 0.125f) f.both.begins(now);
					if (keep) is = f;
					else if (std::max({flashes(of(Up), of(Down)), of(Any) / 2., flashes(of(Begin), of(End)) - 0.5 * f.both.lately(now, kLess)}) > most_) return false;
				}
		}
		std::swap(parts_, would_);
		counted_ = now;
		return true;
	}
	static double flashes(int a, int b) { return std::min(a, b) + (a != b ? 0.5 : 0); }
	Sum sum(const std::vector<Sum>& s, int x, int y) const {
		const size_t row = size_t(across_ + 1), a = size_t(y) * row + size_t(x), b = a + size_t(high_) * row, w = size_t(wide_);
		return s[b + w] - s[b] - s[a + w] + s[a];
	}

	int across_, down_, wide_ = 0, high_ = 0, skip_ = 1;
	float covers_, whole_ = 1;
	double most_;                    // flashes in a second
	std::vector<Part> parts_, would_;
	std::vector<Field> fields_;
	std::vector<Sum> before_, after_, amid_;
	bool shown_ = false, stands_ = false;
	int at_ = 0, slot_ = 0, counted_ = kLong;
};
