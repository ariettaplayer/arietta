// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Systems other than Linux: the helpers run as the listener does (not done: Windows' restricted
// tokens and job objects, macOS's sandbox).
#include "engine/confine.h"

namespace arietta {

Confined confine_helper(const std::vector<std::string>&) { return {}; }

}  // namespace arietta
