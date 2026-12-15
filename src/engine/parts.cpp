// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/parts.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#include "engine/game_music.h"

#if ARIETTA_HAVE_CDIO
#include <cdio/version.h>
#endif
#if ARIETTA_HAVE_RUBBERBAND
#include <rubberband/RubberBandStretcher.h>
#endif
#if ARIETTA_HAVE_OPENSSL
#include <openssl/crypto.h>
#endif

namespace arietta {

std::string ffmpeg_licence(const std::string& said) {
	if (said == "LGPL version 2.1 or later") return "LGPL-2.1-or-later";
	if (said == "LGPL version 3 or later") return "LGPL-3.0-or-later";
	if (said == "GPL version 2 or later") return "GPL-2.0-or-later";
	if (said == "GPL version 3 or later") return "GPL-3.0-or-later";
	return said;   // "nonfree and unredistributable", or words of a later FFmpeg
}

std::vector<Part> engine_parts() {
	std::vector<Part> parts;
	parts.push_back({"FFmpeg", av_version_info(), ffmpeg_licence(avcodec_license()), "decoding"});
#if ARIETTA_HAVE_CDIO
	// "2.4.0 x86_64-pc-linux-gnu": the version is the first word.
	std::string cdio = cdio_version_string ? cdio_version_string : "";
	if (const auto space = cdio.find(' '); space != std::string::npos) cdio.resize(space);
	parts.push_back({"libcdio", cdio, "GPL-3.0-or-later", "cd"});
#endif
	if (game_music_plays()) {
		// 0x000606 for 0.6.6; 0x000600 where the library named no version (before 0.6.3).
		const unsigned v = game_music_emu_version();
		const std::string version = v == 0x000600 ? std::string() : std::to_string(v >> 16) + "." + std::to_string((v >> 8) & 0xFF) + "." + std::to_string(v & 0xFF);
		parts.push_back({"Game Music Emu", version, "LGPL-2.1-or-later", "game"});
	}
#if ARIETTA_HAVE_RUBBERBAND
	parts.push_back({"Rubber Band", RUBBERBAND_VERSION, "GPL-2.0-or-later", "speed"});
#endif
#if ARIETTA_HAVE_OPENSSL
	parts.push_back({"OpenSSL", OpenSSL_version(OPENSSL_VERSION_STRING), "Apache-2.0", "cast"});
#endif
#if ARIETTA_HAVE_UCHARDET
	parts.push_back({"uchardet", "", "MPL-1.1 OR GPL-2.0-or-later OR LGPL-2.1-or-later", "text"});
#endif
	parts.push_back({"SACD decoder by Maxim Anisiutkin", "", "LGPL-2.1-or-later AND GPL-2.0-or-later", "sacd"});
	parts.push_back({"DST decoder (from FFmpeg)", "n9.1", "LGPL-2.1-or-later", "dst"});
#ifdef _WIN32
	parts.push_back({"Steinberg ASIO SDK", "2.3.5", "GPL-3.0-only", "asio"});
#endif
	return parts;
}

}  // namespace arietta
