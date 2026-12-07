// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Which Arietta this is: the version, and the commit it was built from where the sources were a
// git checkout ("0.1.0 (cd01321)", "0.1.0 (cd01321-dirty)" with changes not yet committed).
#include <string>

namespace arietta {

std::string arietta_version();
// The version alone ("0.1.0"), for what Arietta tells others it is (a station, a catalogue).
std::string arietta_release();

}  // namespace arietta
