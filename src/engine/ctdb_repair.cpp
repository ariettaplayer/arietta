// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/ctdb_repair.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace arietta {

namespace {

constexpr uint32_t kPoly = 0x1100b;
constexpr int kOrder = 65535;

struct Field {
	std::vector<uint16_t> exp;       // 2^n for n in [0, 2 * 65535)
	std::vector<int> log;            // of each nonzero value
	Field() : exp(2 * kOrder), log(65536, -1) {
		uint32_t v = 1;
		for (int n = 0; n < kOrder; ++n) {
			exp[n] = (uint16_t)v;
			log[v] = n;
			v <<= 1;
			if (v & 0x10000) v ^= kPoly;
		}
		for (int n = kOrder; n < 2 * kOrder; ++n) exp[n] = exp[n - kOrder];
	}
};

const Field& field() {
	static const Field f;
	return f;
}

uint16_t mul(uint16_t a, uint16_t b) {
	if (!a || !b) return 0;
	const Field& f = field();
	return f.exp[f.log[a] + f.log[b]];
}

uint16_t divide(uint16_t a, uint16_t b) {
	if (!a) return 0;
	const Field& f = field();
	return f.exp[f.log[a] - f.log[b] + kOrder];
}

// The polynomial c (lowest power first) at x.
uint16_t value_at(const std::vector<uint16_t>& c, uint16_t x) {
	uint16_t v = 0;
	for (size_t i = c.size(); i-- > 0;) v = (uint16_t)(mul(v, x) ^ c[i]);
	return v;
}

}  // namespace

uint16_t gf16_mul(uint16_t a, uint16_t b) { return mul(a, b); }

uint16_t gf16_pow2(int n) {
	n %= kOrder;
	if (n < 0) n += kOrder;
	return field().exp[n];
}

CtdbSyndromes::CtdbSyndromes(const CdToc& toc, int npar)
    : span_(ctdb_span(toc)), npar_(std::clamp(npar, 0, 64)), s_((size_t)npar_ * kCtdbStrideWords, 0), next_(span_.from) {
	pending_.reserve(kCtdbStrideWords);
}

void CtdbSyndromes::add(int64_t at, const uint8_t* samples, size_t frames) {
	const int64_t a = std::max(at, span_.from), b = std::min(at + (int64_t)frames, span_.to);
	if (b <= a || broken_ || npar_ == 0) return;
	if (a != next_) {
		broken_ = true;
		return;
	}
	const Field& f = field();
	for (int64_t i = a; i < b; ++i) {
		const uint8_t* s = samples + (i - at) * 4;
		pending_.push_back((uint16_t)(s[0] | s[1] << 8));
		pending_.push_back((uint16_t)(s[2] | s[3] << 8));
		if (pending_.size() < (size_t)kCtdbStrideWords) continue;
		// Horner's way: everything so far one row further from the end, and this row added.
		for (int k = 0; k < npar_; ++k) {
			uint16_t* row = s_.data() + (size_t)k * kCtdbStrideWords;
			if (k == 0)
				for (int p = 0; p < kCtdbStrideWords; ++p) row[p] ^= pending_[(size_t)p];
			else
				for (int p = 0; p < kCtdbStrideWords; ++p) row[p] = (uint16_t)((row[p] ? f.exp[f.log[row[p]] + k] : 0) ^ pending_[(size_t)p]);
		}
		pending_.clear();
		++row_;
	}
	next_ = b;
}

std::string CtdbSyndromes::parity() const {
	std::string out(s_.size() * 2, '\0');
	for (size_t i = 0; i < s_.size(); ++i) {
		out[2 * i] = (char)(s_[i] & 0xff);
		out[2 * i + 1] = (char)(s_[i] >> 8);
	}
	return out;
}

namespace {

// Words of the parity a try with doubted places leaves over to check its answer.
constexpr int kSpare = 2;

std::vector<uint16_t> times(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, size_t most = SIZE_MAX) {
	std::vector<uint16_t> c(std::min(a.size() + b.size() - 1, most), 0);
	for (size_t i = 0; i < a.size(); ++i)
		for (size_t j = 0; j < b.size() && i + j < c.size(); ++j) c[i + j] ^= mul(a[i], b[j]);
	return c;
}

// Berlekamp and Massey: the shortest rule c (c[0] = 1) by which sum c[i] s[k - i] = 0, k >= len.
int massey(const uint16_t* s, int n, std::vector<uint16_t>& c) {
	c.assign(1, 1);
	std::vector<uint16_t> b{1};
	int len = 0, shift = 1;
	uint16_t last = 1;
	for (int k = 0; k < n; ++k) {
		uint16_t delta = s[k];
		for (int i = 1; i <= len && i < (int)c.size(); ++i) delta ^= mul(c[(size_t)i], s[k - i]);
		if (!delta) {
			++shift;
			continue;
		}
		const uint16_t factor = divide(delta, last);
		std::vector<uint16_t> before = c;
		if (c.size() < b.size() + (size_t)shift) c.resize(b.size() + (size_t)shift, 0);
		for (size_t i = 0; i < b.size(); ++i) c[i + (size_t)shift] ^= mul(factor, b[i]);
		if (2 * len <= k) {
			len = k + 1 - len;
			b = std::move(before);
			last = delta;
			shift = 1;
		} else ++shift;
	}
	c.resize((size_t)len + 1, 0);
	return len;
}

// One column: its error syndromes d (npar of them) and the rows taken as doubtful (in order);
// what is wrong in which row into `out`. False where more is wrong than the parity reaches with
// `spare` of its words left over to check the answer.
bool decode_column(const std::vector<uint16_t>& d, int64_t rows, const std::vector<int64_t>& erased, std::vector<std::pair<int64_t, uint16_t>>& out, int spare = 0) {
	const int npar = (int)d.size(), f = (int)erased.size();
	if (f + spare > npar) return false;
	// The places known: their locator, and the syndromes with them taken out (Forney's).
	std::vector<uint16_t> gamma{1};
	for (const int64_t m : erased) gamma = times(gamma, {1, gf16_pow2((int)(rows - m))});
	const std::vector<uint16_t> xi = times(d, gamma, (size_t)npar);
	std::vector<uint16_t> lambda;
	const int len = massey(xi.data() + f, npar - f, lambda);
	if (2 * len + spare > npar - f || lambda[(size_t)len] == 0) return false;
	// Chien: the rows whose locator 2^(rows - m) is a root of the errors' rule turned round.
	std::vector<int64_t> where;
	for (int64_t m = 1; len > 0 && m <= rows && (int)where.size() <= len; ++m)
		if (value_at(lambda, gf16_pow2(-(int)(rows - m))) == 0) where.push_back(m);
	if ((int)where.size() != len) return false;
	for (const int64_t m : where)
		if (std::binary_search(erased.begin(), erased.end(), m)) return false;
	where.insert(where.end(), erased.begin(), erased.end());
	// Forney: how each is wrong.
	const std::vector<uint16_t> psi = times(lambda, gamma);
	const std::vector<uint16_t> omega = times(d, psi, (size_t)npar);
	std::vector<uint16_t> derivative(psi.size() > 1 ? psi.size() - 1 : 1, 0);
	for (size_t i = 1; i < psi.size(); i += 2) derivative[i - 1] = psi[i];
	for (const int64_t m : where) {
		const uint16_t x = gf16_pow2((int)(rows - m)), inverse = gf16_pow2(-(int)(rows - m));
		const uint16_t below = value_at(derivative, inverse);
		if (!below) return false;
		const uint16_t error = mul(x, divide(value_at(omega, inverse), below));
		if (error) out.emplace_back(m, error);
	}
	return true;
}

}  // namespace

CtdbRepair ctdb_plan_repair(const CtdbSyndromes& ours, const std::string& parity, const std::vector<CtdbDoubt>& doubts) {
	CtdbRepair r;
	const int npar = ours.npar();
	const int64_t rows = ours.span().strides;
	if (!ours.complete()) {
		r.why = "the rip was not read whole, in order";
		return r;
	}
	if (npar < 2 || parity.size() < (size_t)npar * kCtdbStrideWords * 2) {
		r.why = "the database's parity is not there or too short";
		return r;
	}
	if (rows < 1 || rows >= kOrder) {
		r.why = "the disc is too short or too long for its code";
		return r;
	}
	const int64_t music_from = ours.span().music_from;
	// The doubted places by column: (rank, row), the least trusted first, each row once.
	std::vector<std::vector<std::pair<int, int64_t>>> doubted((size_t)kCtdbStrideWords);
	for (const CtdbDoubt& v : doubts) {
		const int64_t word = v.word - music_from * 2;
		if (word < 0) continue;
		const int64_t m = word / kCtdbStrideWords;
		if (m < 1 || m > rows) continue;
		doubted[(size_t)(word % kCtdbStrideWords)].emplace_back(v.rank, m);
	}
	for (auto& e : doubted) {
		std::sort(e.begin(), e.end());
		std::vector<int64_t> seen;
		std::erase_if(e, [&](const std::pair<int, int64_t>& x) {
			if (std::find(seen.begin(), seen.end(), x.second) != seen.end()) return true;
			seen.push_back(x.second);
			return false;
		});
	}
	// The `count` least trusted rows of a column, in order of rows.
	auto least_trusted = [&](const std::vector<std::pair<int, int64_t>>& e, size_t count) {
		std::vector<int64_t> rows_of;
		for (size_t i = 0; i < count && i < e.size(); ++i) rows_of.push_back(e[i].second);
		std::sort(rows_of.begin(), rows_of.end());
		return rows_of;
	};
	const auto& s = ours.values();
	const uint8_t* given = (const uint8_t*)parity.data();
	std::vector<uint16_t> d((size_t)npar);
	std::vector<std::pair<int64_t, uint16_t>> found;
	// A column's error syndromes into d; false where nothing is wrong in it.
	auto syndromes_of = [&](int p) {
		bool any = false;
		for (int k = 0; k < npar; ++k) {
			const size_t at = (size_t)p + (size_t)k * kCtdbStrideWords;
			d[(size_t)k] = (uint16_t)((given[2 * at] | given[2 * at + 1] << 8) ^ s[at]);
			any = any || d[(size_t)k];
		}
		return any;
	};
	auto fixes_of = [&](int p, std::vector<CtdbFix>& out, bool checked) {
		for (const auto& [m, error] : found) {
			const int64_t word = p + (int64_t)kCtdbStrideWords * m;
			out.push_back({music_from + word / 2, (int)(word % 2), error, checked});
		}
	};
	for (int p = 0; p < kCtdbStrideWords; ++p) {
		if (!syndromes_of(p)) continue;
		++r.columns;
		found.clear();
		const auto& known = doubted[(size_t)p];
		// Without the places the reading doubted first: that answer is checked best (the
		// errors' rule must have as many roots among the disc's rows as it has errors). Where it
		// finds more wrong than the parity reaches: with all the doubted places, then the least
		// trusted of them, fewer each time, each try leaving two words of the parity over to
		// check its answer. (Seen on a real disc: with as many doubted places as words of parity,
		// nothing checks the answer, and in a column full of other tracks' doubts the "answer"
		// was wrong and spoilt a track that the parity alone put right.) Last, as many errors as the
		// parity can put right at all, with nothing left over: that answer is said to be unchecked.
		bool done = decode_column(d, rows, {}, found, kSpare), checked = true;
		for (size_t count = std::min(known.size(), (size_t)npar); !done && count > 0; --count) {
			found.clear();
			done = decode_column(d, rows, least_trusted(known, count), found, kSpare);
			if (done) r.erased += (int64_t)count;
		}
		if (!done) {
			found.clear();
			done = decode_column(d, rows, {}, found);
			checked = false;
			if (done) ++r.unchecked;
		}
		if (!done) {
			++r.beyond;
			r.beyond_columns.push_back(p);
			continue;
		}
		fixes_of(p, r.fixes, checked);
	}
	auto in_order = [](const CtdbFix& a, const CtdbFix& b) { return a.frame != b.frame ? a.frame < b.frame : a.channel < b.channel; };
	std::sort(r.fixes.begin(), r.fixes.end(), in_order);
	// A few columns beyond reach: what the same tries give with no word left over to check them.
	if (r.beyond > 0 && r.beyond <= kCtdbMostGuessedColumns)
		for (const int p : r.beyond_columns) {
			syndromes_of(p);
			const auto& known = doubted[(size_t)p];
			size_t made = 0;
			for (size_t count = std::min(known.size(), (size_t)npar); count > 0 && made < (size_t)kCtdbGuessesPerColumn; --count) {
				found.clear();
				if (!decode_column(d, rows, least_trusted(known, count), found, 0) || found.empty()) continue;
				CtdbGuess g{p, {}};
				fixes_of(p, g.fixes, false);
				std::sort(g.fixes.begin(), g.fixes.end(), in_order);
				const bool again = std::any_of(r.guesses.end() - (std::ptrdiff_t)made, r.guesses.end(), [&](const CtdbGuess& h) {
					return std::equal(h.fixes.begin(), h.fixes.end(), g.fixes.begin(), g.fixes.end(), [](const CtdbFix& a, const CtdbFix& b) {
						return a.frame == b.frame && a.channel == b.channel && a.error == b.error;
					});
				});
				if (again) continue;
				r.guesses.push_back(std::move(g));
				++made;
			}
		}
	if (r.beyond > 0) {
		r.why = "more is wrong than the database's parity can put right, in " + std::to_string(r.beyond) + " of its " + std::to_string(kCtdbStrideWords) + " columns";
		return r;
	}
	r.ok = true;
	return r;
}

namespace {

// CRC-32 (reflected, 0xEDB88320) as a register that zero bytes pass through: an operator on its
// 32 bits, kept as the images of each bit, for runs of 2^i zero bytes.
struct ZeroRuns {
	std::array<std::array<uint32_t, 32>, 48> run{};
	static uint32_t apply(const std::array<uint32_t, 32>& op, uint32_t v) {
		uint32_t out = 0;
		for (int i = 0; v; ++i, v >>= 1)
			if (v & 1) out ^= op[(size_t)i];
		return out;
	}
	ZeroRuns() {
		for (int i = 0; i < 32; ++i) {
			uint32_t c = 1u << i;
			for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
			run[0][(size_t)i] = c;
		}
		for (size_t n = 1; n < run.size(); ++n)
			for (int i = 0; i < 32; ++i) run[n][(size_t)i] = apply(run[n - 1], apply(run[n - 1], 1u << i));
	}
	uint32_t pass(uint32_t v, uint64_t bytes) const {
		for (size_t n = 0; bytes && n < run.size(); ++n, bytes >>= 1)
			if (bytes & 1) v = apply(run[n], v);
		return v;
	}
};

uint32_t raw_byte(uint32_t r, uint8_t byte) {
	r ^= byte;
	for (int k = 0; k < 8; ++k) r = r & 1 ? 0xedb88320u ^ (r >> 1) : r >> 1;
	return r;
}

}  // namespace

uint32_t ctdb_mended_crc(const CdToc& toc, uint32_t crc, const std::vector<CtdbFix>& fixes) {
	static const ZeroRuns zeros;
	const CtdbSpan span = ctdb_span(toc);
	const uint64_t length = (uint64_t)(span.to - span.from) * 4;
	// What the fixes change, as a CRC of their own without the start and end values (the CRC is
	// affine: crc(a xor e) = crc(a) xor raw(e) for equal lengths).
	uint32_t r = 0;
	uint64_t at = 0;
	std::vector<CtdbFix> sorted = fixes;
	std::sort(sorted.begin(), sorted.end(), [](const CtdbFix& a, const CtdbFix& b) { return a.frame != b.frame ? a.frame < b.frame : a.channel < b.channel; });
	for (const CtdbFix& f : sorted) {
		if (f.frame < span.from || f.frame >= span.to) continue;
		const uint64_t byte = (uint64_t)(f.frame - span.from) * 4 + (uint64_t)f.channel * 2;
		if (byte < at) continue;
		r = zeros.pass(r, byte - at);
		r = raw_byte(r, (uint8_t)(f.error & 0xff));
		r = raw_byte(r, (uint8_t)(f.error >> 8));
		at = byte + 2;
	}
	r = zeros.pass(r, length - at);
	return crc ^ r;
}

}  // namespace arietta
