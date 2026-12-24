// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Looks at the network that are given up (net.h), the same on every system.
#include "engine/net.h"

#include <algorithm>

namespace arietta::net {

namespace {

constexpr int kLookAgain = 50;     // ms

thread_local const std::atomic<bool>* t_asked = nullptr;

}  // namespace

GiveUp::GiveUp(const std::atomic<bool>& asked) : before_(t_asked) { t_asked = &asked; }

GiveUp::~GiveUp() { t_asked = before_; }

bool given_up() { return t_asked && *t_asked; }

int one_wait(int left_ms) {
	if (!t_asked) return left_ms;
	return left_ms < 0 ? kLookAgain : std::min(left_ms, kLookAgain);
}

}  // namespace arietta::net
