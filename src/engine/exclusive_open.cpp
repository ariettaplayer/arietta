// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/exclusive_open.h"

#include <iterator>

namespace arietta {

ExclusiveOpening open_exclusively(size_t forms, bool by_clock, const std::function<OpenAnswer(size_t, bool)>& attempt,
                                  const std::function<bool()>& wait_again) {
	for (;;) {
		bool busy = false;
		for (size_t form = 0; form < forms && !busy; ++form) {
			bool timed = by_clock;
			OpenAnswer answer = attempt(form, timed);
			if (answer == OpenAnswer::Busy && !timed) {
				timed = true;
				answer = attempt(form, timed);
			}
			if (answer == OpenAnswer::Taken || answer == OpenAnswer::Other) return {answer, form, timed};
			busy = answer == OpenAnswer::Busy;
		}
		if (!busy) return {};
		if (!wait_again()) return {OpenAnswer::Busy, 0, false};
	}
}

std::optional<int> wait_for_own_close(int tries, std::optional<int64_t> closed_ms_ago) {
	static constexpr int kWaits[] = {10, 20, 40, 80, 150};
	if (tries < 0 || tries >= (int)std::size(kWaits)) return std::nullopt;
	if (!closed_ms_ago || *closed_ms_ago < 0 || *closed_ms_ago > 1000) return std::nullopt;
	return kWaits[tries];
}

}  // namespace arietta
