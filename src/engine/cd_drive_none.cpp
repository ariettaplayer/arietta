// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Built without libcdio: no drives, and a track of a disc cannot be opened.
#include "engine/cd_drive.h"

namespace arietta {

bool cd_support() { return false; }
std::vector<std::string> cd_drives() { return {}; }

DiscState disc_state(const std::string&, bool* changed, bool) {
	if (changed) *changed = false;
	return DiscState::Gone;
}

double CdDisc::seconds() const {
	double s = 0;
	for (const CdAudioTrack& t : tracks) s += t.seconds();
	return s;
}

bool read_cd(const std::string&, CdDisc&, std::string* why) {
	if (why) *why = "Arietta was built without libcdio, which reads audio CDs";
	return false;
}

bool eject_cd(const std::string&, std::string* why) {
	if (why) *why = "Arietta was built without libcdio";
	return false;
}

std::unique_ptr<Source> open_cd_track(const TrackRef& ref) { throw SourceError("Arietta was built without libcdio, which reads audio CDs: " + ref.path); }

}  // namespace arietta
