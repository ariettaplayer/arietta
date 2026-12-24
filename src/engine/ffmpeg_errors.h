// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What FFmpeg says went wrong, for the sources that read with it.
#include <string>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}

namespace arietta {

inline std::string av_err(int e) {
	char buf[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(e, buf, sizeof buf);
	return buf;
}

// FFmpeg's readers end at a place of a file that cannot be read (a disk with a bad spot, a share that
// went away) as they end at the file's end, whatever av_read_frame() answers; the reader of its bytes
// alone keeps the reason. Why a local file could not be read on, in words; empty where it was read to
// its end.
inline std::string why_not_read_on(const AVFormatContext* file) {
	const int e = file && file->pb ? file->pb->error : 0;
	return e < 0 && e != AVERROR_EOF ? "the file could not be read on: " + av_err(e) : std::string();
}

// The reason stays until it is taken away, and FFmpeg looks here and there in a file before it plays
// (at its end, for its length). After opening and after a jump: what cannot be read is to be met again
// on the way.
inline void forget_read_errors(AVFormatContext* file) {
	if (!file || !file->pb) return;
	file->pb->error = 0;
	file->pb->eof_reached = 0;
}

}  // namespace arietta
