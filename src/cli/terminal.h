// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The terminal of the command-line programs, as far as it differs from system to system: keys
// as they are pressed (no Enter needed, nothing echoed), and text in UTF-8.
#include <cstddef>

namespace arietta::cli {

// Text out in UTF-8 (on Windows the console's code page is set to it; elsewhere it is already).
void prepare_console();

// Keys one at a time, unechoed (where the input is a terminal), until keys_as_typed() or the
// program's end.
void keys_as_pressed();
void keys_as_typed();

// The bytes of keys pressed since the last call, waiting up to `timeout_ms`: how many; -1 if
// none came; 0 when no more can come (the input is not a terminal and has ended). The arrows
// come as a terminal sends them: ESC [ A (up), B (down), C (right), D (left).
long read_keys(char* to, size_t n, int timeout_ms);

}  // namespace arietta::cli
