// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the engine is made of besides Arietta's own code: the libraries it links and the code of
// others it carries, each with its version where it says one (asked of the library itself where
// it can be, so a system's newer library is named as it is), its licence as an SPDX expression,
// and what Arietta uses it for as a key (the window says it in words of its own: the engine's
// words are not translated). The About part of Settings lists them, with the app's own (Qt,
// TagLib, SQLite, the typeface).
#include <string>
#include <vector>

namespace arietta {

struct Part {
	std::string name;
	std::string version;   // empty where the part says none
	std::string licence;   // SPDX ("LGPL-2.1-or-later"), or the library's own words where it has no such name
	std::string use;       // "decoding", "cd", "game", "speed", "cast", "text", "sacd", "dst", "asio"
};

// Those this build has (libcdio, Game Music Emu, Rubber Band, OpenSSL and uchardet only where it
// was built with them; Steinberg's ASIO SDK on Windows).
std::vector<Part> engine_parts();

// FFmpeg's licence in SPDX words, from what libavcodec says of itself ("LGPL version 2.1 or
// later"): a distribution's FFmpeg is often built as GPL.
std::string ffmpeg_licence(const std::string& said);

}  // namespace arietta
