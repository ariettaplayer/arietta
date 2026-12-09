// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A QR code (ISO/IEC 18004) of some bytes: what a phone's camera reads to open an address. Byte
// mode only, any of the forty versions and four levels of error correction; the smallest
// version that holds the bytes at the level asked for, then the highest level that version
// still holds them at (a code on a screen is read better with more), and the mask the standard's
// penalties choose. Pure arithmetic, nothing drawn.
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace arietta {

enum class QrLevel { Low, Medium, Quartile, High };     // 7, 15, 25 and 30 % of the code may be lost

struct QrCode {
	int version = 0;                   // 1 to 40
	int size = 0;                      // modules a side: 17 + 4 * version
	QrLevel level = QrLevel::Medium;
	int mask = 0;                      // 0 to 7
	std::vector<uint8_t> modules;      // size * size, row by row: 1 dark

	bool dark(int x, int y) const { return x >= 0 && y >= 0 && x < size && y < size && modules[(size_t)y * (size_t)size + (size_t)x] != 0; }
};

// Nothing where the bytes do not fit into version 40 at the level asked for. `mask` 0 to 7
// forces one (for tests); -1 lets the penalties choose. `raise`: a higher level where the
// version allows it.
std::optional<QrCode> qr_code(std::string_view bytes, QrLevel least = QrLevel::Medium, int mask = -1, bool raise = true);

// How many bytes a version holds at a level, in byte mode.
int qr_capacity(int version, QrLevel level);

}  // namespace arietta
