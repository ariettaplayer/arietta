// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Mending a rip with the CUETools database's parity (what CUETools calls repair).
//
// The database keeps, for each rip it knows, a Reed-Solomon code over the disc's audio: the
// 16-bit words from track 1's start (left, right, left, ...) stand in rows of 11760 words (5880
// samples, ten sectors); the first row and what lies after the last whole row but one are left
// out (as for the disc's CRC: ctdb_span). Column p of rows 1..L is a code word in GF(2^16)
// (x^16 + x^12 + x^3 + x + 1, generator 2), whose npar syndromes S_k(p) = sum over m of
// w[p + 11760 m] * 2^(k (L - m)) the database hands out as the parity: u16, little-endian, S_k(p)
// at word p + 11760 k. A rip's own syndromes against those are the syndromes of what it got
// wrong; in each column up to npar/2 wrong words are found and put right (Berlekamp-Massey,
// Chien, Forney). The result is right only where the disc's CRC then agrees with the entry's:
// ctdb_mended_crc() says so before anything is written.
//
// An answer checks itself only where words of the parity are left over once it is found (two of them:
// one wrong answer in four thousand million). npar/2 errors use them all: then a column that is wrong
// in some other way, as every one is where the entry is of another pressing, passes for one with
// npar/2 errors by chance (with eight words some 3 in 1000 of a long disc's columns, with two words
// half of them), and what it "puts right" was right. CtdbFix::checked says which kind a fix is of.
//
// After what CUETools (GPL-2.0-or-later) computes, as its sources and the research behind this
// show; written anew.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/cd_toc.h"
#include "engine/ctdb.h"

namespace arietta {

constexpr int kCtdbStrideWords = 11760;

// A rip's syndromes, worked out as its samples come in the disc's order (each frame once, in
// order; what lies outside the span is passed over).
class CtdbSyndromes {
public:
	CtdbSyndromes(const CdToc& toc, int npar);
	void add(int64_t at, const uint8_t* samples, size_t frames);
	// Every row of the span was given, in order.
	bool complete() const { return row_ == span_.strides && !broken_; }
	int npar() const { return npar_; }
	const CtdbSpan& span() const { return span_; }
	// S_k(p) at p + 11760 k: the parity of these samples, as the database would keep it.
	const std::vector<uint16_t>& values() const { return s_; }
	std::string parity() const;      // the same as the database's file (u16 little-endian)

private:
	CtdbSpan span_;
	int npar_;
	std::vector<uint16_t> s_;
	int64_t next_ = 0;               // the frame expected next
	int64_t row_ = 0;                // rows (of the span) taken in
	std::vector<uint16_t> pending_;  // the words of the row being filled
	bool broken_ = false;
};

// A word to put right: the sample `frame` (from LSN 0), its channel (0 left, 1 right), and what to
// xor it with.
struct CtdbFix {
	int64_t frame = 0;
	int channel = 0;
	uint16_t error = 0;
	bool checked = true;             // two words of the parity were left over to check its column's answer
};

// For a column beyond reach: an answer the parity gives with none of its words left over to check
// it. A guess, to be made only where a track's sums or the disc's CRC then prove it.
struct CtdbGuess {
	int column = 0;
	std::vector<CtdbFix> fixes;      // in the order of the disc
};

// Guesses are looked for only where so few columns are beyond reach, so many at most for each.
constexpr int kCtdbMostGuessedColumns = 4;
constexpr int kCtdbGuessesPerColumn = 8;

struct CtdbRepair {
	bool ok = false;                 // every column with something wrong could be put right
	std::string why;                 // where not
	std::vector<CtdbFix> fixes;      // in the order of the disc
	int columns = 0;                 // columns that had anything wrong
	int beyond = 0;                  // of which more is wrong than the parity can put right
	std::vector<int> beyond_columns; // which (word % kCtdbStrideWords, from track 1's start)
	int unchecked = 0;               // columns whose answer nothing was left over to check: their fixes are to
	                                 // be made only where a track's sums or the disc's CRC then prove them
	int64_t erased = 0;              // samples taken as known to be doubtful (erasures)
	std::vector<CtdbGuess> guesses;  // for the columns beyond reach, where they are few
};

// What the database's parity (at least npar * 23520 bytes; a longer file holds more rows of the
// same code, of which the first npar are used) says is wrong with a rip of these syndromes: per
// column of the code, up to (errors * 2 + erasures) <= npar. Erasures are samples the reading
// doubted (SecureReader::doubtful_words): such a place costs half of what an error nobody knew
// of costs. Not ok where any column is
// beyond reach (`beyond` counts them); `fixes` then holds those of the other columns, which only
// a check of their own (a track's sums against the databases') may let be made.
// A sample the reading doubted: its word (disc frame * 2 + channel) and how little it is to be
// trusted (0 the least: never given; then came several ways and flagged, came several ways,
// flagged though the same at every read).
struct CtdbDoubt {
	int64_t word = 0;
	int rank = 0;
};
// Where a column has more doubted places than the parity takes, or they do not explain what is
// wrong, the least trusted of them are tried as erasures, fewer each time (Forney's generalised
// minimum distance decoding), and then none. Where at most kCtdbMostGuessedColumns columns are
// still beyond reach, the same tries with no word of the parity left over give `guesses`.
CtdbRepair ctdb_plan_repair(const CtdbSyndromes& ours, const std::string& parity, const std::vector<CtdbDoubt>& doubts = {});

// The disc's CRC (as CtdbSum::disc) of the rip whose CRC was `crc`, with these fixes made.
uint32_t ctdb_mended_crc(const CdToc& toc, uint32_t crc, const std::vector<CtdbFix>& fixes);

// The arithmetic, for the tests.
uint16_t gf16_mul(uint16_t a, uint16_t b);
uint16_t gf16_pow2(int n);           // 2^n

}  // namespace arietta
