// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether a moving picture flashes more than people with photosensitive epilepsy can be expected to
// bear: the thresholds of WCAG 2.2 ("general flash and red flash thresholds"), on a screen of 1024 pixels' width that it fills.
//
// A general flash is a rise and a fall of the relative luminance (or the other way round) by a tenth of the
// largest there is, the darker of the two below 0.8. A red flash is a change to and from a saturated red
// (R at least 0.8 of R + G + B, all three linear) by more than 0.2 in the CIE 1976 UCS diagram: red gives seizures at
// less light. More than three of either kind within a second, over more than a
// quarter of any field of 341 by 256 pixels (10 degrees of what one sees), are too many. What is finer
// than a tenth of a degree and balanced does not count, so the light is averaged over cells of 3 pixels.
// Black has no colour, and WCAG names none for it: here it is a grey as any other. Every other light has one, however little.
//
// Two answers for each kind, and the picture is over the limit by either:
// `scattered`, the largest part of such a field that is in the middle of a flash at one moment, of the cells that each flash
// more than three times in that second, whether they do so in step or each for itself. In the middle of one is a cell
// that is bright on what is mostly dark or dark on what is mostly bright (or either, where it is as often the one as the
// other), not one at rest between two: a thin line that wanders over many places is in few of them at a time. (`spots`
// counts those at rest too. It is not what WCAG's "occurring concurrently" says, only the most there could be to it.)
// `together`, the most flashes in a second that each take a quarter of a field at once, wherever in it: also those that
// come in other places each time. What rises and what falls are counted apart, so that one does not hide the other. But a
// flash is a rise and a fall or a fall and a rise, and what counts is "the combined area of flashes occurring concurrently":
// one part may light up while the next goes out. So the turns are also counted by whether they begin a flash or end it, and
// all together, two to a flash, and it is the most of the three. (Where all of it rises at once, for some parts as the
// beginning and for others as the end of a flash, that is one turn.) What goes on without a pause (something bright that moves
// across) is one rise and one fall, however long it takes.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

class FlashCheck {
public:
	struct Result {
		double scattered = 0;      // of the worst field: 0 ... 1; above 0.25 is over the limit
		double spots = 0;
		double together = 0;       // flashes a second, over at least a quarter of a field; above 3 is over the limit
		double red_scattered = 0, red_together = 0;   // the same for red flashes
		double brightest = 0;      // the largest part of the most light there is, averaged over a field
		double light = 0;          // the same of the whole picture, on average (to see that it did not become duller)
		int frames = 0;
		bool within() const { return scattered <= 0.25 && together <= 3 && red_scattered <= 0.25 && red_together <= 3; }
	};

	// Frames of `width` by `height` pixels, `fps` a second, RGB in the first three of four bytes.
	// (At most 64 a second.) `apart`: a field is looked for at every so many cells only, for the films of a test that has many: 3 of its 85 by 64
	// hide no more than a twelfth of one.
	FlashCheck(int width, int height, double fps, int apart = 1) : w_(width), h_(height), second_((int)std::lround(fps)) {
		step_ = std::max(1, (int)std::lround(width * 3 / 1024.0));
		cw_ = (w_ + step_ - 1) / step_, ch_ = (h_ + step_ - 1) / step_;      // (the last ones lie over those before them)
		fw_ = std::min(cw_, (int)std::lround(341.0 / 1024 * w_ / step_)), fh_ = std::min(ch_, (int)std::lround(256.0 / 1024 * w_ / step_));
		levels_.resize((size_t)cw_ * ch_);
		reds_.resize(levels_.size());
		for (int i = 0; i < 256; ++i) {
			const double v = i / 255.0;
			linear_[i] = (float)(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
		}
		// Every place a field can have.
		for (int y = 0; y + fh_ <= ch_; ++y)
			for (int x = 0; x + fw_ <= cw_; ++x)
				if ((x % apart == 0 || x + fw_ == cw_) && (y % apart == 0 || y + fh_ == ch_)) places_.push_back({x, y});
		for (Kind* k : {&general_, &red_}) k->cells.resize(levels_.size()), k->fields.resize(places_.size());
	}
	// `red`, `blue`: where in the four bytes they are (RGBA: 0 and 2, Qt's RGB32: 2 and 0).
	void frame(const uint8_t* data, size_t stride, int red = 0, int blue = 2) {
		std::vector<double> light(levels_.size());
		const int now = result_.frames++;
		for (int cy = 0; cy < ch_; ++cy)
			for (int cx = 0; cx < cw_; ++cx) {
				double r = 0, g = 0, b = 0;
				const int left = std::min(cx * step_, w_ - step_), top = std::min(cy * step_, h_ - step_);
				for (int y = top; y < top + step_; ++y) {
					const uint8_t* p = data + (size_t)y * stride + (size_t)left * 4;
					for (int x = 0; x < step_; ++x, p += 4) r += linear_[p[red]], g += linear_[p[1]], b += linear_[p[blue]];
				}
				const double n = step_ * step_;
				r /= n, g /= n, b /= n;
				const size_t at = (size_t)cy * cw_ + cx;
				light[at] = 0.2126 * r + 0.7152 * g + 0.0722 * b;
				if (const int t = levels_[at].turn((float)light[at], now == 0)) general_.cells[at].turned(now, t, second_);
				if (const int t = reds_[at].turn(r, g, b, now == 0)) red_.cells[at].turned(now, t, second_);
			}
		look(general_, now, result_.scattered, result_.together, result_.spots);
		double red_spots = 0;
		look(red_, now, result_.red_scattered, result_.red_together, red_spots);
		const std::vector<double> l = sums([&](size_t at) { return light[at]; });
		double all = 0;
		for (const double v : light) all += v / (double)light.size();
		result_.light += (all - result_.light) / result_.frames;
		for (const Place& p : places_) result_.brightest = std::max(result_.brightest, part(l, p));
	}
	const Result& result() const { return result_; }

private:
	static constexpr int kAtOnce = 4;          // frames within which cells turn "at once"
	// When a cell turned: up (1) or down (-1).
	struct Cell {
		int up = -1, down = -1, begins = -1, ends = -1, next = 0;
		uint64_t bright = 0;                                    // frame by frame, the last in the lowest bit
		std::array<int, 7> turns{-1, -1, -1, -1, -1, -1, -1};   // the last seven, a ring
		void turned(int now, int way, int second) {
			const int last = std::max(up, down);
			(begins > ends && now - last < second ? ends : begins) = now;      // (after a second's rest another one begins)
			(way > 0 ? up : down) = now;
			turns[(size_t)next] = now;
			next = (next + 1) % 7;
		}
		int within(int now, int second) const {
			int n = 0;
			for (const int t : turns) n += t >= 0 && now - t < second;
			return n;
		}
		bool is_bright() const { return up > down; }
		bool turned_ever() const { return up >= 0 || down >= 0; }
		void framed() { bright = bright << 1 | (uint64_t)is_bright(); }
		// Whether it is now what it mostly is.
		bool at_rest(int second) const {
			const int n = std::popcount(bright << (64 - second));
			return (is_bright() ? n : second - n) > 0.6 * second;
		}
	};
	// The relative luminance of a cell: the way it went last, and the lowest and highest since then.
	struct Level {
		float low = 0, high = 0;
		int going = 0;
		int turn(float v, bool first) {
			if (first) low = high = v;
			low = std::min(low, v);
			high = std::max(high, v);
			if (going <= 0 && v - low >= 0.1f && low < 0.8f) return low = high = v, going = 1;
			if (going >= 0 && high - v >= 0.1f && v < 0.8f) return low = high = v, going = -1;
			return 0;
		}
	};
	// Its colour: whether it became a saturated red last, and how far from now's lies the farthest there was since then (of
	// the red ones, while it is red). Kept are the outermost of them in eight directions.
	struct Red {
		struct Colour { float u = 0, v = 0; };
		std::array<Colour, 8> out{};
		bool in = false;
		static float along(const Colour& c, int i) {
			const float a = i & 1 ? c.u + c.v : c.u, b = i & 1 ? c.v - c.u : c.v;       // (every 45 degrees)
			return i < 4 ? (i < 2 ? a : b) : (i < 6 ? -a : -b);
		}
		int turn(double r, double g, double b, bool first) {
			const double sum = r + g + b;
			// (0.1978, 0.4683: a grey's.)
			Colour c{0.1978f, 0.4683f};
			const bool black = sum <= 0, red = !black && r >= 0.8 * sum;
			if (!black) {
				const double x = 0.4124 * r + 0.3576 * g + 0.1805 * b, y = 0.2126 * r + 0.7152 * g + 0.0722 * b, z = 0.0193 * r + 0.1192 * g + 0.9505 * b;
				const double d = x + 15 * y + 3 * z;
				c = {(float)(4 * x / d), (float)(9 * y / d)};
			}
			if (first) out.fill(c), in = red;
			float apart = 0;
			for (const Colour& o : out) apart = std::max(apart, std::hypot(c.u - o.u, c.v - o.v));
			// (No two saturated reds lie so far apart: a change by so much leads to one or away from one.)
			if (apart > 0.2f && red != in) return out.fill(c), (in = red) ? 1 : -1;
			if (!in || red)
				for (int i = 0; i < 8; ++i)
					if (along(c, i) > along(out[(size_t)i], i)) out[(size_t)i] = c;
			return 0;
		}
	};
	struct Place { int x, y; };
	// One field's flashes, by the frames in which a quarter of it began to do each of these.
	struct Field {
		struct Way { bool on = false; std::vector<int> began; } up, down, begin, end, any;
		std::vector<int> both;                                  // (when it began to begin and to end, all of it up or all down)
	};
	struct Kind { std::vector<Cell> cells; std::vector<Field> fields; };

	template <typename F> std::vector<double> sums(const F& v) const {
		std::vector<double> s((size_t)(cw_ + 1) * (ch_ + 1), 0.0);
		for (int y = 0; y < ch_; ++y)
			for (int x = 0; x < cw_; ++x)
				s[(size_t)(y + 1) * (cw_ + 1) + x + 1] = (double)v((size_t)y * cw_ + x) + s[(size_t)y * (cw_ + 1) + x + 1] + s[(size_t)(y + 1) * (cw_ + 1) + x] - s[(size_t)y * (cw_ + 1) + x];
		return s;
	}
	double part(const std::vector<double>& s, const Place& p) const {
		const size_t a = (size_t)p.y * (cw_ + 1), b = (size_t)(p.y + fh_) * (cw_ + 1);
		return (s[b + p.x + fw_] - s[b + p.x] - s[a + p.x + fw_] + s[a + p.x]) / ((double)fw_ * fh_);
	}
	// How many cells of each field do each of three things, added up all at once: twenty bits for each.
	template <typename F> void add_up(std::vector<uint64_t>& s, const std::vector<Cell>& cells, const F& what) const {
		s.assign((size_t)(cw_ + 1) * (ch_ + 1), 0);
		for (int y = 0; y < ch_; ++y) {
			uint64_t row = 0;
			const size_t above = (size_t)y * (cw_ + 1), here = above + cw_ + 1;
			for (int x = 0; x < cw_; ++x) row += what(cells[(size_t)y * cw_ + x]), s[here + x + 1] = s[above + x + 1] + row;
		}
	}
	double part(const std::vector<uint64_t>& s, const Place& p, int which) const {
		const size_t a = (size_t)p.y * (cw_ + 1), b = (size_t)(p.y + fh_) * (cw_ + 1);
		return (double)((s[b + p.x + fw_] - s[b + p.x] - s[a + p.x + fw_] + s[a + p.x]) >> 20 * which & 0xFFFFF) / ((double)fw_ * fh_);
	}
	void look(Kind& kind, int now, double& scattered, double& together, double& spots) {
		bool ever = false;
		for (Cell& c : kind.cells) c.framed(), ever |= c.turned_ever();
		if (!ever) return;
		const auto just = [&](int t) { return (uint64_t)(t >= 0 && now - t < kAtOnce); };
		add_up(turned_, kind.cells, [&](const Cell& c) { return just(c.up) | just(c.down) << 20 | just(std::max(c.up, c.down)) << 40; });
		add_up(flashed_, kind.cells, [&](const Cell& c) { return just(c.begins) | just(c.ends) << 20; });
		// (Three flashes are six turns.)
		add_up(often_, kind.cells, [&](const Cell& c) { const bool often = c.within(now, second_) > 6; return (uint64_t)often | (uint64_t)(often && !c.at_rest(second_)) << 20; });
		const auto old = [&](std::vector<int>& turns) { while (!turns.empty() && now - turns.front() >= second_) turns.erase(turns.begin()); };
		const auto follow = [&](Field::Way& way, double much) {
			if (much > 0.25 && !way.on) way.on = true, way.began.push_back(now);
			else if (much < 0.125) way.on = false;                  // (so that a hesitation is not a second one)
			old(way.began);
		};
		const auto flashes = [](size_t a, size_t b) { return (double)std::min(a, b) + (a != b ? 0.5 : 0); };
		const auto lately = [&](const Field::Way& way) { return !way.began.empty() && now - way.began.back() < kAtOnce; };
		for (size_t i = 0; i < places_.size(); ++i) {
			Field& f = kind.fields[i];
			spots = std::max(spots, part(often_, places_[i], 0));
			scattered = std::max(scattered, part(often_, places_[i], 1));
			const double rising = part(turned_, places_[i], 0), falling = part(turned_, places_[i], 1);
			follow(f.up, rising), follow(f.down, falling), follow(f.any, part(turned_, places_[i], 2));
			follow(f.begin, part(flashed_, places_[i], 0)), follow(f.end, part(flashed_, places_[i], 1));
			if (lately(f.begin) && lately(f.end) && std::max(f.begin.began.back(), f.end.began.back()) == now && std::min(rising, falling) < 0.125) f.both.push_back(now);
			old(f.both);
			together = std::max({together, flashes(f.up.began.size(), f.down.began.size()), (double)f.any.began.size() / 2,
			                     flashes(f.begin.began.size(), f.end.began.size()) - 0.5 * (double)f.both.size()});
		}
	}

	int w_, h_, second_, step_ = 1, cw_ = 0, ch_ = 0, fw_ = 0, fh_ = 0;
	std::vector<Level> levels_;
	std::vector<Red> reds_;
	std::vector<Place> places_;
	std::vector<uint64_t> turned_, flashed_, often_;
	Kind general_, red_;
	std::array<float, 256> linear_{};
	Result result_;
};
