// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How a device is opened for Arietta alone where its driver does not do what it says: the order in
// which formats and ways are tried, and how long a device in use is waited for. No Windows in here,
// so that every kind of refusal is tested on every system (wasapi_output.cpp does the asking).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

namespace arietta {

// What a device said to one try.
enum class OpenAnswer {
	Taken,
	Format,     // not in this format: the next one may do
	Busy,       // in use (or, in some systems, only not in this way)
	Other,      // gone, not allowed, broken: no other try helps
};

struct ExclusiveOpening {
	OpenAnswer answer = OpenAnswer::Format;   // Taken, or why nothing was
	size_t form = 0;                          // the one taken
	bool timed = false;                       // by the clock, not woken by the device
};

// Tries the forms in their order, each carrying the stream exactly. `attempt(form, timed)` asks and
// opens, with nothing left over from the try before. A form the device refuses, also one it had said
// it takes, gives way to the next. "In use" is asked again by the clock at once, since some systems
// say so where only waking a program for each buffer is refused. In use both ways,
// `wait_again()` waits a moment and says whether to begin again.
// `by_clock`: this device is known never to wake anybody, so it is opened by the clock straight away.
ExclusiveOpening open_exclusively(size_t forms, bool by_clock, const std::function<OpenAnswer(size_t form, bool timed)>& attempt,
                                  const std::function<bool()>& wait_again);

// A device Arietta itself has just let go of may say for a moment that it is in use. How long to
// wait before try number `tries` + 1, in ms; nothing where it is not worth it: another program has
// it (Arietta did not close it within the last second), or it has been waited for long enough
// (300 ms in all).
std::optional<int> wait_for_own_close(int tries, std::optional<int64_t> closed_ms_ago);

}  // namespace arietta
