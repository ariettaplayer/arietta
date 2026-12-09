// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Real-time priority for a thread that feeds a sound device, so that a busy computer cannot make the
// audio wait. Asked for directly first; where the system does not allow that to ordinary programs,
// from the desktop's broker for it (RealtimeKit, on the system bus), as sound servers do; inside a
// Flatpak from the desktop's portal for it, which passes the question on with the thread's real number.
#include <string>

namespace arietta {

// For the calling thread. Returns how it went, in words ("FIFO 60", "RealtimeKit, priority 20",
// "the desktop's portal, priority 20"), or an empty string if the thread stays an ordinary one.
std::string make_thread_realtime(int wanted_priority);

// Whether this program runs in a Flatpak's sandbox.
bool in_flatpak();

}  // namespace arietta
