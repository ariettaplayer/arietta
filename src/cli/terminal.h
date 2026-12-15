// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The terminal of the command-line programs, as far as it differs from system to system: keys
// as they are pressed (no Enter needed, nothing echoed), and text in UTF-8.
#include <cstddef>

namespace arietta::cli {

// Text out in UTF-8. On Windows the console's code pages are set to it, and put back as they were
// when the program ends (a PowerShell window is the listener's own); elsewhere it is UTF-8 already.
// Every program that writes to a terminal calls it first: one that did not printed "·" and "®" as
// "┬╖" and "┬«" in a console of code page 437 (arietta-endpoint, 2026-12-15).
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
