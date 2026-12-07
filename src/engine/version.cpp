// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/version.h"

#include "arietta_commit.h"   // written at every build by cmake/version.cmake

namespace arietta {

std::string arietta_version() {
	const std::string commit = ARIETTA_COMMIT;
	return std::string(ARIETTA_ENGINE_VERSION) + (commit.empty() ? "" : " (" + commit + ")");
}

std::string arietta_release() { return ARIETTA_ENGINE_VERSION; }

}  // namespace arietta
