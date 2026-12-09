// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/qr_code.h"

#include <algorithm>
#include <cstdlib>

namespace arietta {

namespace {

// From the standard's table 9, by level (L, M, Q, H) and version: the error correction
// codewords of each block, and how many blocks.
constexpr int8_t kEccPerBlock[4][41] = {
    {-1, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30}};
constexpr int8_t kBlocks[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8, 8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81}};

// The level's two bits in the format information (M is 00, L 01, H 10, Q 11).
constexpr int kLevelBits[4] = {1, 0, 3, 2};

// The modules of a version that carry codewords (all but the patterns, timing, format and version information).
int data_modules(int version) {
	int n = (16 * version + 128) * version + 64;
	if (version >= 2) {
		const int align = version / 7 + 2;
		n -= (25 * align - 10) * align - 55;
		if (version >= 7) n -= 36;
	}
	return n;
}

int data_codewords(int version, QrLevel level) {
	const int l = (int)level;
	return data_modules(version) / 8 - kEccPerBlock[l][version] * kBlocks[l][version];
}

int count_bits(int version) { return version < 10 ? 8 : 16; }

// Where the alignment patterns are centred, along either side.
std::vector<int> alignment_places(int version) {
	if (version == 1) return {};
	const int count = version / 7 + 2;
	const int step = version == 32 ? 26 : (version * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
	std::vector<int> at((size_t)count);
	at[0] = 6;
	for (int i = count - 1, place = version * 4 + 10; i >= 1; --i, place -= step) at[(size_t)i] = place;
	return at;
}

// Arithmetic in GF(256) with x^8 + x^4 + x^3 + x^2 + 1.
uint8_t times(uint8_t a, uint8_t b) {
	int z = 0;
	for (int i = 7; i >= 0; --i) {
		z = (z << 1) ^ ((z >> 7) * 0x11D);
		z ^= ((b >> i) & 1) * a;
	}
	return (uint8_t)z;
}

// The generator polynomial of a degree, without its leading 1, highest power first.
std::vector<uint8_t> generator(int degree) {
	std::vector<uint8_t> g((size_t)degree, 0);
	g.back() = 1;
	uint8_t root = 1;
	for (int i = 0; i < degree; ++i) {
		for (size_t j = 0; j < g.size(); ++j) {
			g[j] = times(g[j], root);
			if (j + 1 < g.size()) g[j] ^= g[j + 1];
		}
		root = times(root, 0x02);
	}
	return g;
}

std::vector<uint8_t> remainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& g) {
	std::vector<uint8_t> r(g.size(), 0);
	for (uint8_t b : data) {
		const uint8_t factor = b ^ r[0];
		r.erase(r.begin());
		r.push_back(0);
		for (size_t i = 0; i < r.size(); ++i) r[i] ^= times(g[i], factor);
	}
	return r;
}

struct Grid {
	int size;
	std::vector<uint8_t> dark, fixed;       // fixed: a function module, which no codeword or mask touches
	explicit Grid(int n) : size(n), dark((size_t)n * (size_t)n, 0), fixed((size_t)n * (size_t)n, 0) {}
	void set(int x, int y, bool d) {
		const size_t i = (size_t)y * (size_t)size + (size_t)x;
		dark[i] = d;
		fixed[i] = 1;
	}
	bool at(int x, int y) const { return dark[(size_t)y * (size_t)size + (size_t)x] != 0; }
	bool is_fixed(int x, int y) const { return fixed[(size_t)y * (size_t)size + (size_t)x] != 0; }
};

void draw_finder(Grid& g, int cx, int cy) {
	for (int dy = -4; dy <= 4; ++dy)
		for (int dx = -4; dx <= 4; ++dx) {
			const int x = cx + dx, y = cy + dy;
			if (x < 0 || y < 0 || x >= g.size || y >= g.size) continue;
			const int d = std::max(std::abs(dx), std::abs(dy));
			g.set(x, y, d != 2 && d != 4);
		}
}

void draw_format(Grid& g, QrLevel level, int mask) {
	const int data = kLevelBits[(int)level] << 3 | mask;
	int rem = data;
	for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
	const int bits = (data << 10 | rem) ^ 0x5412;
	const auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
	// Beside the finder at the top left ...
	for (int i = 0; i <= 5; ++i) g.set(8, i, bit(i));
	g.set(8, 7, bit(6));
	g.set(8, 8, bit(7));
	g.set(7, 8, bit(8));
	for (int i = 9; i < 15; ++i) g.set(14 - i, 8, bit(i));
	// ... and again beside the other two.
	for (int i = 0; i < 8; ++i) g.set(g.size - 1 - i, 8, bit(i));
	for (int i = 8; i < 15; ++i) g.set(8, g.size - 15 + i, bit(i));
	g.set(8, g.size - 8, true);              // always dark
}

void draw_version(Grid& g, int version) {
	if (version < 7) return;
	int rem = version;
	for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
	const long bits = (long)version << 12 | rem;
	for (int i = 0; i < 18; ++i) {
		const bool d = ((bits >> i) & 1) != 0;
		const int a = g.size - 11 + i % 3, b = i / 3;
		g.set(a, b, d);
		g.set(b, a, d);
	}
}

void draw_patterns(Grid& g, int version) {
	for (int i = 0; i < g.size; ++i) {
		g.set(6, i, i % 2 == 0);
		g.set(i, 6, i % 2 == 0);
	}
	draw_finder(g, 3, 3);
	draw_finder(g, g.size - 4, 3);
	draw_finder(g, 3, g.size - 4);
	const std::vector<int> at = alignment_places(version);
	const size_t n = at.size();
	for (size_t i = 0; i < n; ++i)
		for (size_t j = 0; j < n; ++j) {
			if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;     // where the finders are
			for (int dy = -2; dy <= 2; ++dy)
				for (int dx = -2; dx <= 2; ++dx) g.set(at[i] + dx, at[j] + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
		}
	draw_format(g, QrLevel::Medium, 0);       // (a place holder, so those modules count as fixed)
	draw_version(g, version);
}

// The codewords in their zigzag, two columns at a time from the right, up and down by turns.
void draw_codewords(Grid& g, const std::vector<uint8_t>& words) {
	size_t i = 0;
	const size_t bits = words.size() * 8;
	for (int right = g.size - 1; right >= 1; right -= 2) {
		if (right == 6) right = 5;           // (the vertical timing pattern)
		for (int step = 0; step < g.size; ++step)
			for (int j = 0; j < 2; ++j) {
				const int x = right - j;
				const bool upward = ((right + 1) & 2) == 0;
				const int y = upward ? g.size - 1 - step : step;
				if (g.is_fixed(x, y)) continue;
				if (i < bits) g.dark[(size_t)y * (size_t)g.size + (size_t)x] = (words[i >> 3] >> (7 - (i & 7))) & 1;
				++i;                         // (what is left over stays light: the remainder bits)
			}
	}
}

bool masked(int mask, int x, int y) {
	switch (mask) {
	case 0: return (x + y) % 2 == 0;
	case 1: return y % 2 == 0;
	case 2: return x % 3 == 0;
	case 3: return (x + y) % 3 == 0;
	case 4: return (x / 3 + y / 2) % 2 == 0;
	case 5: return x * y % 2 + x * y % 3 == 0;
	case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
	default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
	}
}

void apply_mask(Grid& g, int mask) {
	for (int y = 0; y < g.size; ++y)
		for (int x = 0; x < g.size; ++x)
			if (!g.is_fixed(x, y) && masked(mask, x, y)) g.dark[(size_t)y * (size_t)g.size + (size_t)x] ^= 1;
}

// The standard's four penalties (section 7.8.3): runs of five or more, blocks of two by two, what
// looks like a finder, and how far from half the modules are dark.
long penalty(const Grid& g) {
	const int n = g.size;
	long total = 0;
	const auto dark = [&](int x, int y, bool across) { return across ? g.at(x, y) : g.at(y, x); };
	for (int across = 0; across < 2; ++across)
		for (int line = 0; line < n; ++line) {
			int run = 1;
			for (int i = 1; i <= n; ++i) {
				if (i < n && dark(i, line, across) == dark(i - 1, line, across)) {
					++run;
					continue;
				}
				if (run >= 5) total += 3 + (run - 5);
				run = 1;
			}
			// 1:1:3:1:1, with four light modules before or after it (beyond the edge counts as light).
			const auto light = [&](int from, int to) {
				for (int i = from; i < to; ++i)
					if (i >= 0 && i < n && dark(i, line, across)) return false;
				return true;
			};
			for (int i = 0; i + 7 <= n; ++i) {
				static constexpr bool kPattern[7] = {true, false, true, true, true, false, true};
				bool same = true;
				for (int k = 0; k < 7 && same; ++k) same = dark(i + k, line, across) == kPattern[k];
				if (same && (light(i - 4, i) || light(i + 7, i + 11))) total += 40;
			}
		}
	for (int y = 0; y + 1 < n; ++y)
		for (int x = 0; x + 1 < n; ++x) {
			const bool d = g.at(x, y);
			if (g.at(x + 1, y) == d && g.at(x, y + 1) == d && g.at(x + 1, y + 1) == d) total += 3;
		}
	long dark_count = 0;
	for (uint8_t d : g.dark) dark_count += d;
	const long cells = (long)n * n;
	total += std::labs(dark_count * 2 - cells) * 10 / cells * 10;
	return total;
}

}  // namespace

int qr_capacity(int version, QrLevel level) {
	if (version < 1 || version > 40) return 0;
	return (data_codewords(version, level) * 8 - 4 - count_bits(version)) / 8;
}

std::optional<QrCode> qr_code(std::string_view bytes, QrLevel least, int mask, bool raise) {
	int version = 1;
	while (version <= 40 && qr_capacity(version, least) < (int)bytes.size()) ++version;
	if (version > 40) return std::nullopt;
	QrLevel level = least;
	if (raise)
		for (int l = (int)least + 1; l <= (int)QrLevel::High; ++l)
			if (qr_capacity(version, (QrLevel)l) >= (int)bytes.size()) level = (QrLevel)l;

	// The bits: byte mode (0100), the count, the bytes, up to four zeros to end, then whole
	// bytes, then the two padding bytes by turns.
	const int capacity = data_codewords(version, level) * 8;
	std::vector<bool> bits;
	const auto put = [&](unsigned value, int count) {
		for (int i = count - 1; i >= 0; --i) bits.push_back(((value >> i) & 1) != 0);
	};
	put(0x4, 4);
	put((unsigned)bytes.size(), count_bits(version));
	for (char c : bytes) put((uint8_t)c, 8);
	put(0, std::min(4, capacity - (int)bits.size()));
	put(0, (8 - (int)bits.size() % 8) % 8);
	for (uint8_t pad = 0xEC; (int)bits.size() < capacity; pad ^= 0xEC ^ 0x11) put(pad, 8);
	std::vector<uint8_t> data(bits.size() / 8, 0);
	for (size_t i = 0; i < bits.size(); ++i) data[i >> 3] |= (uint8_t)(bits[i] << (7 - (i & 7)));

	// Split into blocks (the short ones first), each with its error correction; then by turns.
	const int l = (int)level;
	const int blocks = kBlocks[l][version], ecc = kEccPerBlock[l][version];
	const int raw = data_modules(version) / 8;
	const int short_blocks = blocks - raw % blocks;
	const int short_length = raw / blocks;
	const std::vector<uint8_t> g = generator(ecc);
	std::vector<std::vector<uint8_t>> parts;
	size_t k = 0;
	for (int i = 0; i < blocks; ++i) {
		const size_t length = (size_t)(short_length - ecc + (i < short_blocks ? 0 : 1));
		std::vector<uint8_t> part(data.begin() + (long)k, data.begin() + (long)(k + length));
		k += length;
		const std::vector<uint8_t> correction = remainder(part, g);
		if (i < short_blocks) part.push_back(0);            // (a gap, left out when they are interleaved)
		part.insert(part.end(), correction.begin(), correction.end());
		parts.push_back(std::move(part));
	}
	std::vector<uint8_t> words;
	for (size_t i = 0; i < parts[0].size(); ++i)
		for (size_t j = 0; j < parts.size(); ++j)
			if (i != (size_t)(short_length - ecc) || (int)j >= short_blocks) words.push_back(parts[j][i]);

	const int size = version * 4 + 17;
	Grid grid(size);
	draw_patterns(grid, version);
	draw_codewords(grid, words);

	int chosen = mask;
	if (chosen < 0 || chosen > 7) {
		long least_penalty = -1;
		for (int m = 0; m < 8; ++m) {
			Grid tried = grid;
			apply_mask(tried, m);
			draw_format(tried, level, m);
			const long p = penalty(tried);
			if (least_penalty < 0 || p < least_penalty) {
				least_penalty = p;
				chosen = m;
			}
		}
	}
	apply_mask(grid, chosen);
	draw_format(grid, level, chosen);

	QrCode code;
	code.version = version;
	code.size = size;
	code.level = level;
	code.mask = chosen;
	code.modules = std::move(grid.dark);
	return code;
}

}  // namespace arietta
