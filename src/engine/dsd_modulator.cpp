// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dsd_modulator.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <numbers>

namespace arietta {

namespace {

using Complex = std::complex<double>;

// The numbers of a polynomial in 1/z with these roots (which come in pairs that mirror each
// other, so the numbers are real).
std::vector<double> from_roots(const std::vector<Complex>& roots) {
	std::vector<Complex> poly = {1.0};
	for (const Complex& r : roots) {
		poly.push_back(0.0);
		for (size_t i = poly.size() - 1; i > 0; --i) poly[i] -= r * poly[i - 1];
	}
	std::vector<double> real(poly.size());
	for (size_t i = 0; i < poly.size(); ++i) real[i] = poly[i].real();
	return real;
}

// The roots of the Legendre polynomial of degree n, by Newton's method.
std::vector<double> legendre_roots(unsigned n) {
	std::vector<double> roots(n);
	for (unsigned i = 0; i < n; ++i) {
		double x = std::cos(std::numbers::pi * (i + 0.75) / (n + 0.5));
		for (int round = 0; round < 100; ++round) {
			double p0 = 1, p1 = x;
			for (unsigned k = 2; k <= n; ++k) {
				const double p2 = ((2.0 * k - 1) * x * p1 - (k - 1.0) * p0) / k;
				p0 = p1;
				p1 = p2;
			}
			if (n == 1) p0 = 1;
			const double slope = n * (x * p1 - p0) / (x * x - 1);
			const double step = p1 / slope;
			x -= step;
			if (std::fabs(step) < 1e-15) break;
		}
		roots[i] = x;
	}
	return roots;
}

// Where a Butterworth high-pass of this order, turning at angle `turn` (radians per sample),
// has its poles.
std::vector<Complex> butterworth_poles(unsigned order, double turn) {
	std::vector<Complex> poles(order);
	const double w = std::tan(turn / 2);
	for (unsigned k = 0; k < order; ++k) {
		const Complex s = std::polar(1.0, std::numbers::pi * (2.0 * k + order + 1) / (2.0 * order));
		const Complex high = w / s;                       // low-pass turned into high-pass
		poles[k] = (1.0 + high) / (1.0 - high);           // and brought to the sample rate
	}
	return poles;
}

double value_at(const std::vector<double>& b, const std::vector<double>& a, double angle) {
	Complex num = 0, den = 0;
	for (size_t k = 0; k < b.size(); ++k) {
		const Complex turn = std::polar(1.0, -angle * (double)k);
		num += b[k] * turn;
		den += a[k] * turn;
	}
	return std::abs(num / den);
}

double highest(const std::vector<double>& b, const std::vector<double>& a) {
	double most = 0;
	for (int i = 0; i <= 4096; ++i) most = std::max(most, value_at(b, a, std::numbers::pi * i / 4096.0));
	return most;
}

}  // namespace

ModulatorDesign ModulatorDesign::make(unsigned order, double dsd_rate, double band_hz, double peak_gain) {
	ModulatorDesign d;
	if (order < 1 || order > 8 || dsd_rate <= 0 || band_hz <= 0 || band_hz >= dsd_rate / 4 || peak_gain <= 1.0) return d;
	const double edge = 2 * std::numbers::pi * band_hz / dsd_rate;
	std::vector<Complex> zeros;
	for (const double x : legendre_roots(order)) zeros.push_back(std::polar(1.0, x * edge));
	const std::vector<double> b = from_roots(zeros);
	// The higher the high-pass turns, the more the noise is raised above the band: look for the
	// turning point at which the most it is raised by is what was asked for.
	double low = 1e-4, high = std::numbers::pi * 0.95;
	for (int round = 0; round < 100; ++round) {
		const double mid = 0.5 * (low + high);
		if (highest(b, from_roots(butterworth_poles(order, mid))) > peak_gain) high = mid;
		else low = mid;
	}
	d.order = order;
	d.rate = dsd_rate;
	d.band_hz = band_hz;
	d.peak_gain = peak_gain;
	d.b = b;
	d.a = from_roots(butterworth_poles(order, low));
	return d;
}

double ModulatorDesign::noise_db(double hz) const {
	if (!valid()) return 0;
	return 20 * std::log10(std::max(value_at(b, a, 2 * std::numbers::pi * hz / rate), 1e-300));
}

// --- Looking ahead (see dsd_modulator.h) ---
//
// Eight ways of going on. Each has the filter's state as the plain modulator keeps it (state k:
// what is already known of the sum due k + 1 samples from now), the sum of the squares of its
// errors since the best way's (so the best has 0), and its last 64 bits, the newest lowest.
struct DsdModulator::Paths {
	static constexpr unsigned kWays = 8;
	// The error a way may feed back. A way in clean work never errs by more than about 1.06; one
	// that does is either overdriven or not the best, and held so that it cannot run away. (At 1.5
	// ways that were held came to be the best now and then, on a tone of 30 Hz at 0.7, and left
	// 16 dB more noise.)
	static constexpr double kHeld = 1.75;
	// The best way erring by more than this is driven too hard; where that goes on (a measure of it
	// that forgets 1 % a sample passes 8), the ways start again from the bits decided (a way that
	// is held may fall into a pattern it cannot leave by itself).
	static constexpr double kTooHard = 1.5;
	// The dither in the choice (triangular, its peak): without it a small steady level made tones
	// of the search's own, up to 31 dB above the noise around them (at -162 dB, 45 below the plain
	// modulator's whole noise); this much takes them away for 3 dB more noise.
	static constexpr double kDither = 0.06;
	// Two sets, the ways as they are and as they go on, which change places at every sample.
	// A way's state is kept in a row of ten numbers, the last two always 0, so that "the state
	// one sample on" (each number taken from the one after it) can be read in pairs.
	static constexpr unsigned kRow = kMaxOrder + 2;
	struct Set {
		alignas(64) double state[kWays][kRow];
		double cost[kWays];
		uint64_t bits[kWays];
	};
	Set sets[2];
	unsigned now = 0;
	uint64_t taken = 0;                // samples since the start
	unsigned byte = 0, in_byte = 0;    // the bits going out, as they gather
	double strain = 0;
	void clear() {
		now = 0;
		for (Set& set : sets)
			for (auto& s : set.state) std::fill(std::begin(s), std::end(s), 0.0);
		std::fill(std::begin(sets[0].bits), std::end(sets[0].bits), 0u);
		start_from(0);
		taken = 0;
		byte = in_byte = 0;
		strain = 0;
	}
	// Only way `w` goes on, from nothing (the others are dropped); its bits are all the ways' bits.
	void start_from(unsigned w) {
		Set& s = sets[now];
		for (unsigned p = 0; p < kWays; ++p) {
			s.cost[p] = p == w ? 0.0 : std::numeric_limits<double>::infinity();
			s.bits[p] = s.bits[w];
		}
	}
};

namespace {

// Sorts eight sums with the numbers of the ways that go with them (19 comparisons, the fewest
// that sort eight).
// (Without a branch: which way a comparison goes is as good as random here, and a branch the
// processor guesses wrong costs more than both ways.)
[[gnu::always_inline]] inline void order_pair(double* c, unsigned* n, unsigned a, unsigned b) {
	const double ca = c[a], cb = c[b];
	const unsigned na = n[a], nb = n[b];
	const unsigned swap = 0u - (unsigned)(cb < ca);         // all ones where b comes first
	c[a] = std::min(ca, cb);
	c[b] = std::max(ca, cb);
	n[a] = (nb & swap) | (na & ~swap);
	n[b] = (na & swap) | (nb & ~swap);
}
[[gnu::always_inline]] inline void sort_eight(double* c, unsigned* n) {
	order_pair(c, n, 0, 2); order_pair(c, n, 1, 3); order_pair(c, n, 4, 6); order_pair(c, n, 5, 7);
	order_pair(c, n, 0, 4); order_pair(c, n, 1, 5); order_pair(c, n, 2, 6); order_pair(c, n, 3, 7);
	order_pair(c, n, 0, 1); order_pair(c, n, 2, 3); order_pair(c, n, 4, 5); order_pair(c, n, 6, 7);
	order_pair(c, n, 2, 4); order_pair(c, n, 3, 5);
	order_pair(c, n, 1, 4); order_pair(c, n, 3, 6);
	order_pair(c, n, 1, 2); order_pair(c, n, 3, 4); order_pair(c, n, 5, 6);
}

}  // namespace

size_t DsdModulator::process_ahead(const double* in, size_t count, uint8_t* out, size_t out_step) {
	using P = Paths;
	constexpr unsigned K = P::kWays;
	constexpr double inf = std::numeric_limits<double>::infinity();
	P& ways = *ahead_paths_;
	P::Set* was = &ways.sets[ways.now];
	P::Set* will = &ways.sets[ways.now ^ 1];
	// The gains as numbers of this function's own: written through a pointer, the ways' states
	// could be them as far as the compiler knows, and it would read them again after every one.
	double e_gain[kMaxOrder], w_gain[kMaxOrder];
	std::copy(std::begin(e_gain_), std::end(e_gain_), e_gain);
	std::copy(std::begin(w_gain_), std::end(w_gain_), w_gain);
	uint64_t noise = noise_;
	uint64_t overloads = 0;
	size_t made = 0;
	for (size_t i = 0; i < count; ++i) {
		const double x = in[i];
		noise ^= noise << 13;
		noise ^= noise >> 7;
		noise ^= noise << 17;
		const double d = P::kDither * (((double)(uint32_t)noise + (double)(uint32_t)(noise >> 32)) * (1.0 / 4294967296.0) - 1.0);
		// Each way with both bits: the better of the two in one list, the other in another.
		double w[K], e_up[K], e_down[K];
		double better[K], worse[K];
		unsigned better_n[K], worse_n[K];         // way * 2, + 1 for the bit down
		_Pragma("GCC unroll 8") for (unsigned p = 0; p < K; ++p) {
			w[p] = was->state[p][0];
			const double y = x + w[p];
			e_up[p] = 1.0 - y;
			e_down[p] = -1.0 - y;
			const double a = e_up[p] - d, b = e_down[p] - d;
			const double up = was->cost[p] + a * a, down = was->cost[p] + b * b;
			const unsigned down_better = (unsigned)(down < up);
			better[p] = std::min(up, down);
			worse[p] = std::max(up, down);
			better_n[p] = 2 * p + down_better;
			worse_n[p] = 2 * p + (1u - down_better);
		}
		// The eight smallest of both. The better ones sorted; of the worse ones only those below the
		// last of those can be among them (few, as a rule none), and they sorted too; then the eight
		// are the smaller of better[r] and worse[7 - r] (one half of a bitonic merge, the worse list
		// filled up with infinities). The very best is better[0], which no worse one beats.
		sort_eight(better, better_n);
		double beat[K];
		unsigned beat_n[K], m = 0;
		_Pragma("GCC unroll 8") for (unsigned p = 0; p < K; ++p) {
			beat[m] = worse[p];
			beat_n[m] = worse_n[p];
			m += (unsigned)(worse[p] < better[K - 1]);
		}
		for (unsigned j = m; j < K; ++j) beat[j] = inf;
		for (unsigned j = 1; j < m; ++j)
			for (unsigned i = j; i > 0 && beat[i] < beat[i - 1]; --i) {
				std::swap(beat[i], beat[i - 1]);
				std::swap(beat_n[i], beat_n[i - 1]);
			}
		unsigned from[K];
		double sum[K];
		_Pragma("GCC unroll 8") for (unsigned r = 0; r < K; ++r) {
			const unsigned take_worse = 0u - (unsigned)(beat[K - 1 - r] < better[r]);
			from[r] = (beat_n[K - 1 - r] & take_worse) | (better_n[r] & ~take_worse);
			sum[r] = std::min(better[r], beat[K - 1 - r]);
		}
		const double best = sum[0];
		// The bit 64 samples back goes out, the best way's.
		const bool out_now = ways.taken >= kLookAhead;
		const uint64_t bit = was->bits[from[0] >> 1] >> 63;
		const double best_e = (from[0] & 1) ? e_down[from[0] >> 1] : e_up[from[0] >> 1];
		_Pragma("GCC unroll 8") for (unsigned r = 0; r < K; ++r) {
			const unsigned p = from[r] >> 1;
			const bool down = from[r] & 1;
			double e = down ? e_down[p] : e_up[p];
			e = e > P::kHeld ? P::kHeld : e < -P::kHeld ? -P::kHeld : e;
			const double* __restrict s = was->state[p];
			double* __restrict to = will->state[r];
#if defined(__GNUC__)
			// Two numbers at a time (both halves of the processor's registers at work).
			typedef double Two __attribute__((vector_size(16)));
			const Two e2 = {e, e}, w2 = {w[p], w[p]};
			_Pragma("GCC unroll 4") for (unsigned k = 0; k < kMaxOrder; k += 2) {
				Two next, eg, wg;
				std::memcpy(&next, s + k + 1, sizeof next);
				std::memcpy(&eg, e_gain + k, sizeof eg);
				std::memcpy(&wg, w_gain + k, sizeof wg);
				const Two v = next + eg * e2 + wg * w2;
				std::memcpy(to + k, &v, sizeof v);
			}
#else
			for (unsigned k = 0; k < kMaxOrder; ++k) to[k] = s[k + 1] + e_gain[k] * e + w_gain[k] * w[p];
#endif
			will->cost[r] = (out_now && (was->bits[p] >> 63) != bit) ? inf : sum[r] - best;
			will->bits[r] = (was->bits[p] << 1) | (down ? 0u : 1u);
		}
		std::swap(was, will);
		ways.now ^= 1;
		++ways.taken;
		// Driven too hard: counted, and where it goes on, the ways start again from the best.
		const bool hard = best_e > P::kTooHard || best_e < -P::kTooHard;
		overloads += hard ? 1 : 0;
		ways.strain = ways.strain * 0.99 + (hard ? 1.0 : 0.0);
		if (ways.strain > 8) {
			for (auto& s : was->state) std::fill(std::begin(s), std::end(s), 0.0);
			ways.start_from(0);
			ways.strain = 0;
		}
		if (out_now) {
			ways.byte = (ways.byte << 1) | (unsigned)bit;
			if (++ways.in_byte == 8) {
				out[made * out_step] = (uint8_t)ways.byte;
				++made;
				ways.byte = ways.in_byte = 0;
			}
		}
	}
	noise_ = noise;
	overloads_ += overloads;
	return made;
}

DsdModulator::~DsdModulator() = default;
DsdModulator::DsdModulator(DsdModulator&&) noexcept = default;
DsdModulator& DsdModulator::operator=(DsdModulator&&) noexcept = default;

DsdModulator::DsdModulator(const ModulatorDesign& design, bool look_ahead)
	: order_(design.order), release_(design.rate > 0 ? std::exp(-1.0 / (0.010 * design.rate)) : 0.0) {
	if (look_ahead) {
		ahead_paths_ = std::make_unique<Paths>();
		ahead_paths_->clear();
	}
	// With E the error of each bit, what goes into the decision is the sample plus W = (B/A - 1) E:
	//   w[n] = sum over k from 1 of (b[k] - a[k]) e[n-k] - a[k] w[n-k],   y[n] = x[n] + w[n].
	// It is kept in the form in which each sum is built up over the samples before it is due
	// (state k holds what is already known of w, k + 1 samples ahead): then only one addition
	// lies between one bit and the next, and the rest can be worked out side by side.
	for (unsigned k = 0; k < order_; ++k) {
		e_gain_[k] = design.b[k + 1] - design.a[k + 1];
		w_gain_[k] = -design.a[k + 1];
	}
}

void DsdModulator::reset() {
	std::fill(std::begin(ahead_), std::end(ahead_), 0.0);
	noise_ = kNoiseSeed;
	level_ = 0;
	if (ahead_paths_) ahead_paths_->clear();
}

size_t DsdModulator::finish(uint8_t* out, size_t out_step) {
	if (!ahead_paths_) return 0;
	const double silence[kLookAhead] = {};
	const size_t made = process_ahead(silence, kLookAhead, out, out_step);
	reset();
	return made;
}

size_t DsdModulator::process(const double* in, size_t count, uint8_t* out, size_t out_step) {
	if (ahead_paths_) return process_ahead(in, count, out, out_step);
	double ahead[kMaxOrder + 1];
	std::copy(std::begin(ahead_), std::end(ahead_), ahead);
	const double hold = kHold;
	// Dither where the bit is decided (triangular, its own noise), and not in the error fed back,
	// so that it is shaped out of the band like the bits' own error. Without it a small steady level
	// (a PCM file's offset) made a tone of the modulator's own at offset times the rate, up to
	// -118 dB and 40 dB above the noise around it, and the noise in the band rose by 10 dB. Its size
	// is what the hold leaves (0.25): a bit it turns errs by less than 1 + 0.25, so it is never held
	// (at 0.3 small signals went astray). It narrows the levels the modulator takes without being
	// driven too hard (to 0.61), so it is full only while the input has stayed below 0.4 for the
	// last ten milliseconds or so, and gone from 0.5 (PCM's full scale) on: louder music keeps the
	// modulator's whole range (the ceiling 0.74, as without), and has noise enough of its own.
	const double most = std::max(0.0, hold - 1.0);
	const double release = release_;
	uint64_t noise = noise_;
	double level = level_;
	uint64_t overloads = 0;
	for (size_t i = 0; i + 8 <= count; i += 8) {
		unsigned byte = 0;
		for (unsigned bit = 0; bit < 8; ++bit) {
			const double w = ahead[0];
			const double x = in[i + bit];
			const double y = x + w;
			const double magnitude = std::fabs(x);
			level = magnitude > level ? magnitude : level * release;
			noise ^= noise << 13;
			noise ^= noise >> 7;
			noise ^= noise << 17;
			const double size = most * std::clamp((kDitherNone - level) / (kDitherNone - kDitherFull), 0.0, 1.0);
			const double d = size * ((double)(uint32_t)noise + (double)(uint32_t)(noise >> 32)) * (1.0 / 4294967296.0) - size;
			const bool up = y + d >= 0;
			const double v = up ? 1.0 : -1.0;
			double e = v - y;
			// Driven too hard: the error stays within what a modulator at work ever has, so that
			// it cannot feed on itself.
			if (e > hold || e < -hold) {
				e = e > 0 ? hold : -hold;
				++overloads;
			}
			// (Always eight states: those beyond the order have no gain and stay nothing.)
			for (unsigned k = 0; k < kMaxOrder; ++k) ahead[k] = ahead[k + 1] + e_gain_[k] * e + w_gain_[k] * w;
			byte = (byte << 1) | (up ? 1u : 0u);
		}
		out[(i / 8) * out_step] = (uint8_t)byte;
	}
	std::copy(ahead, ahead + kMaxOrder + 1, std::begin(ahead_));
	noise_ = noise;
	level_ = level;
	overloads_ += overloads;
	return count / 8;
}

}  // namespace arietta
