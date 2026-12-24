// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What is known of a drive before it rips: what it was found to do the last time (kept in a
// file of its own beside the library), or what it is found to do now and what AccurateRip's
// list of drives says its read offset is.
#include <string>

#include "engine/rip_drive.h"
#include "engine/secure_read.h"
#include "library/rip_job.h"

namespace arietta {

// AccurateRip's list of the read offsets people have found for their drives.
constexpr const char* kDriveOffsetsUrl = "http://www.accuraterip.com/accuraterip/DriveOffsets.bin";

// The offset the list gives for a drive (records of 69 bytes: the offset, the name as "VENDOR -
// PRODUCT", how many sent it in); of several entries for one drive, the one most sent in.
// False where the drive is not listed or the list is no such list.
bool drive_offset_listed(const std::string& list, const DriveIdentity& drive, int& offset, int* submissions = nullptr);

// The file beside the library in which drives are kept (one line each).
std::string drive_memory_path(const std::string& library_path);
bool recall_drive(const std::string& memory, const DriveIdentity& drive, DriveTraits& traits);
void remember_drive(const std::string& memory, const DriveIdentity& drive, const DriveTraits& traits);

// Everything at once: the drive as it was kept, else examined now (error pointers, the sectors
// around the program, its cache). Its offset from the list where `fetch` can get it, as long as it is
// not settled and not the list's already. `how` says which in words.
// A drive not yet tried (drive_audition.h) is, which takes some seconds; `told` hears of it before,
// `stop` ends it with the read it is in: what is returned then is not `examined`, and is neither to be
// ripped with nor kept (rip_disc() with a `progress` that says stop asks nothing of the drive, and
// remember_drive() keeps only what is examined).
DriveTraits prepare_drive(RipDrive& drive, const std::string& memory, const RipFetch& fetch, std::string* how = nullptr, const std::function<void()>& told = {},
                          const std::function<bool()>& stop = {});

// Asking the web the plain way (the engine's HTTP), as every request of Arietta says who asks.
RipFetch plain_fetch(int timeout_ms = 20000);

}  // namespace arietta
