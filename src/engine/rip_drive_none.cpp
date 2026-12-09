// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Built without libcdio: no drive can be ripped from.
#include "engine/rip_drive.h"

namespace arietta {

std::unique_ptr<RipDrive> open_rip_drive(const std::string&, std::string* why) {
	if (why) *why = "this build of Arietta cannot read audio CDs";
	return nullptr;
}

}  // namespace arietta
