// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// QR codes (qr_code.h). The symbols below were made by qrencode 4.1 (libqrencode), the
// encoder most Linux systems carry: with the same mask, ours must be the same to the module.
// Which mask the penalties choose differs between encoders (the standard leaves the counting of
// its third rule open), so the comparisons force the mask qrencode chose. Every version at every
// level was also read back by zbar when this was written (a scratch program, not a test: zbar is
// not where the tests run).
#include <gtest/gtest.h>

#include <string>

#include "engine/qr_code.h"

using namespace arietta;

namespace {

const char* const kArietta[] = {
    "#######.##..#.#######",
    "#.....#.#.#.#.#.....#",
    "#.###.#.#.#...#.###.#",
    "#.###.#.#.###.#.###.#",
    "#.###.#.###.#.#.###.#",
    "#.....#...#...#.....#",
    "#######.#.#.#.#######",
    "........#.###........",
    ".##.#.##..#...#.#####",
    "..##.#.##.###.##.#..#",
    ".###..#.#..#....#..##",
    "#...##......#.#......",
    "##.##.###...#.#.#...#",
    "........##..##.#####.",
    "#######.#############",
    "#.....#...#..#.#....#",
    "#.###.#.#.##.####..##",
    "#.###.#.......#.#..#.",
    "#.###.#.###.#..####.#",
    "#.....#.##....##...#.",
    "#######...#.#.####.##",
};

const char* const kAddress[] = {
    "#######...#....##..##.#######",
    "#.....#..#...#.#..##..#.....#",
    "#.###.#.#..#..###...#.#.###.#",
    "#.###.#..#..##.##...#.#.###.#",
    "#.###.#..#..#####..##.#.###.#",
    "#.....#...###.####.##.#.....#",
    "#######.#.#.#.#.#.#.#.#######",
    "........#..#...#.#.#.........",
    "###.#####...#..#.###.##...#..",
    "..#..#.#.#.###........##.#..#",
    "..###.#...###.#..#...####.###",
    ".#.###.####.###..###.###.#.#.",
    "##..#.#.#.##..#..##...##.#.##",
    "#.###..##.##..#..#....##.##.#",
    ".##..#####...#..###.#......##",
    "#.#.#...#.##...#.##..#..##.#.",
    ".#..####..#.#..#.#.#..#....##",
    "..##.......###...##..###..#.#",
    "#.#.####..###.#.#.#..#...#.##",
    ".#...#...##.######.#####.#.#.",
    "#.#####..#.#..#..#..#####....",
    "........####..#..#..#...#.###",
    "#######.#....#....###.#.##.##",
    "#.....#.#..#...######...##...",
    "#.###.#.#...#..#.#..######.##",
    "#.###.#..#.###.....###..##.##",
    "#.###.#.#.###.#.#.##.#..###.#",
    "#.....#.#.#.###..#####...#.#.",
    "#######.#.##..#..#..###..#.##",
};

const char* const kVersion7[] = {
    "#######....#.#####....#....##.#.....#.#######",
    "#.....#...###.#....#.##.#.###...#..#..#.....#",
    "#.###.#.###.#.....#.##..#...##.###.#..#.###.#",
    "#.###.#.######.#..#.#.#.##.#.#...#.##.#.###.#",
    "#.###.#.##.#...##..######.....#.#.###.#.###.#",
    "#.....#.##..#.#..#..#...##.#.#...#....#.....#",
    "#######.#.#.#.#.#.#.#.#.#.#.#.#.#.#.#.#######",
    "........###.##.##..##...#...###.####.........",
    "#.#####..##..#...#..######.#.......#..#####..",
    "...##..##..#..#.#.#..#.##..####..#..#..######",
    "#...###..#...#.....#.##.#####.....#.#.###.##.",
    "##.#.#..#..####.###..#.###.#.#..#..##...#.#..",
    "#.##..####.#.#######.##.#.#.###..#.#..##.#..#",
    "#..#...#.###.#.#.#....##...##.###..##....#.##",
    "..#.#.##.#.###.....####.###.##.##.#.######...",
    "#.#....##.#....#..#...#####.##.####...###.#.#",
    "#..#.##########.#.#.##...###.....#.#.#.....##",
    "######...##..###.#.#..#....#..#.##..##...##.#",
    "..#.#.#.#........#.##.#.#.##.#.#..######.##..",
    "#.#..#.#####.#..#....#.####.#.####..#.#.#.#..",
    "#########.##.#.#..#######.##.###..#.######...",
    "##..#...####...###..#...#####.##...##...#####",
    "....#.#.#.###.#.#.#.#.#.#...##..#.#.#.#.#.#..",
    "#...#...####.....##.#...#.#.#..###..#...####.",
    "..#.###########...#.######.#..#..##.######.##",
    ".#..#..######...#######.#....##.##..#..#....#",
    "#..#..###...####.......#.##..#...##.......##.",
    "#...#....#.#..#####.....#.##.##.#..######.#.#",
    ".##..##.#..##.###.#..#.#...#..#..#...##.##.##",
    "#####..#..####..#...#.###...#.#.#....###..#.#",
    ".####.##.####.####.#..#.#.##.#..#.###..#.#...",
    "##.##....#.#.#...#######.##.#.####.#..##.###.",
    ".##.####.........#####...##..##...#.#...##...",
    "####...##...##.#..##..##...#..##.#.#...#...##",
    "....#.##..####..###.##.#.##.......#..........",
    ".####...#....#..........#..##...##.##.##..###",
    "#..##.#...#..#.####.######.#.###.#..######.#.",
    "........##....##..###...#..##.##...##...#####",
    "#######...#.##.##.###.#.##.#.#...####.#.#.#..",
    "#.....#.#.##.##..##.#...#.#.#####.###...###.#",
    "#.###.#.##.##.#.###.#####..#..#..#########...",
    "#.###.#.##...#.#....##.##..#####.#.#...##.#.#",
    "#.###.#.#..#.#####..#...###.##..#.#.#.#..#.#.",
    "#.....#........#.#####.#.##.#..###.#...#..#..",
    "#######.###......###..#.#.##..#..#.#####.#.#.",
};

template <size_t N>
void same_as(const QrCode& code, const char* const (&rows)[N]) {
	ASSERT_EQ(code.size, (int)N);
	for (int y = 0; y < code.size; ++y) {
		std::string row;
		for (int x = 0; x < code.size; ++x) row += code.dark(x, y) ? '#' : '.';
		EXPECT_EQ(row, rows[y]) << "row " << y;
	}
}

// The format information beside the top left finder, as the 15 bits the standard lists.
std::string format_of(const QrCode& code) {
	std::string bits;
	for (int x : {0, 1, 2, 3, 4, 5, 7}) bits += code.dark(x, 8) ? '1' : '0';
	bits += code.dark(8, 8) ? '1' : '0';
	for (int y : {7, 5, 4, 3, 2, 1, 0}) bits += code.dark(8, y) ? '1' : '0';
	return bits;
}

}  // namespace

TEST(QrCode, TheSameSymbolsAsQrencode) {
	auto a = qr_code("Arietta", QrLevel::Quartile, 0, false);
	ASSERT_TRUE(a);
	EXPECT_EQ(a->version, 1);
	same_as(*a, kArietta);
	auto b = qr_code("http://192.168.1.5:19870/#pair=483920", QrLevel::Low, 0, false);
	ASSERT_TRUE(b);
	EXPECT_EQ(b->version, 3);
	same_as(*b, kAddress);
	// Version 7 and above carry their version beside two finders.
	const std::string long_text = std::string("http://192.168.1.5:19870/#pair=483920&http://192.168.1.5:19870/#pair=483920&http://192.168.1.5:19870/#pair=483920&").substr(0, 110);
	auto c = qr_code(long_text, QrLevel::Medium, 2, false);
	ASSERT_TRUE(c);
	EXPECT_EQ(c->version, 7);
	same_as(*c, kVersion7);
}

TEST(QrCode, HowMuchEachHolds) {
	EXPECT_EQ(qr_capacity(1, QrLevel::Low), 17);
	EXPECT_EQ(qr_capacity(1, QrLevel::Medium), 14);
	EXPECT_EQ(qr_capacity(1, QrLevel::High), 7);
	EXPECT_EQ(qr_capacity(3, QrLevel::Medium), 42);
	EXPECT_EQ(qr_capacity(10, QrLevel::High), 119);
	EXPECT_EQ(qr_capacity(40, QrLevel::Low), 2953);
	EXPECT_EQ(qr_capacity(40, QrLevel::High), 1273);
	EXPECT_EQ(qr_capacity(0, QrLevel::Low), 0);
	EXPECT_EQ(qr_capacity(41, QrLevel::Low), 0);
	// The smallest version that holds it; then the most correction that version allows.
	auto code = qr_code(std::string(42, 'x'), QrLevel::Medium, -1, false);
	ASSERT_TRUE(code);
	EXPECT_EQ(code->version, 3);
	EXPECT_EQ(code->size, 29);
	code = qr_code(std::string(43, 'x'), QrLevel::Medium, -1, false);
	EXPECT_EQ(code->version, 4);
	code = qr_code("Arietta", QrLevel::Medium);
	EXPECT_EQ(code->version, 1);
	EXPECT_EQ(code->level, QrLevel::High);
	EXPECT_TRUE(qr_code(std::string(2953, 'x'), QrLevel::Low));
	EXPECT_FALSE(qr_code(std::string(2954, 'x'), QrLevel::Low));
	EXPECT_FALSE(qr_code(std::string(1274, 'x'), QrLevel::High));
	EXPECT_TRUE(qr_code(""));
}

TEST(QrCode, TheFormatSaysTheLevelAndTheMask) {
	// The standard's table C.1, for mask 0 at each level.
	EXPECT_EQ(format_of(*qr_code("a", QrLevel::Low, 0, false)), "111011111000100");
	EXPECT_EQ(format_of(*qr_code("a", QrLevel::Medium, 0, false)), "101010000010010");
	EXPECT_EQ(format_of(*qr_code("a", QrLevel::Quartile, 0, false)), "011010101011111");
	EXPECT_EQ(format_of(*qr_code("a", QrLevel::High, 0, false)), "001011010001001");
	for (int mask = 0; mask < 8; ++mask) EXPECT_EQ(qr_code("http://10.0.0.17:19870/", QrLevel::Medium, mask)->mask, mask);
	// Left to choose, it takes one of the eight, and a code always has its dark module.
	const auto code = qr_code("http://10.0.0.17:19870/#pair=000123");
	ASSERT_TRUE(code);
	EXPECT_GE(code->mask, 0);
	EXPECT_LE(code->mask, 7);
	EXPECT_TRUE(code->dark(8, code->size - 8));
	EXPECT_FALSE(code->dark(-1, 0));
	EXPECT_FALSE(code->dark(0, code->size));
}
