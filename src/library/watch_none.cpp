// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The folder watch for a system this program has no way of watching on yet: it reports nothing,
// and the library is brought up to date by scans that are asked for.
#include "library/watch.h"

namespace arietta {

struct FolderWatch::Impl {};

FolderWatch::FolderWatch(std::function<void()>, Options) : impl_(new Impl) {}
FolderWatch::~FolderWatch() = default;
bool FolderWatch::available() { return false; }
void FolderWatch::set_roots(std::vector<std::string>) {}
void FolderWatch::wait_until_watching() {}
void FolderWatch::stop() {}
FolderWatch::State FolderWatch::state() const { return {}; }

}  // namespace arietta
