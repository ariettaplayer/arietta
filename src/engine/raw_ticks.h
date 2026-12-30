// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cmath>
#include <cstdint>
#include <string_view>

extern "C" {
#include <libavformat/avformat.h>
}

namespace arietta {

// Whether this reader gives its frames a whole number of ticks that is not their length.
inline bool rounds_its_ticks(const AVFormatContext* fmt) {
	const std::string_view reader = fmt->iformat && fmt->iformat->name ? fmt->iformat->name : "";
	return reader == "dts" || reader == "dtshd" || reader == "ac3" || reader == "eac3";
}

// How many seconds a tick of this stream's times lasts. FFmpeg's readers of bare Dolby and DTS streams
// count in 1/90000 s and give each frame a whole number of them: 1044 where 512 samples at 44.1 kHz last
// 1044.9, so that every place was 0.09 % off, half a second after ten minutes. There a tick is taken for
// as long as the frame's samples say (`frame_ticks`: what the reader gave a frame; its frames are of
// multiples of 256 samples).
inline double seconds_per_tick(const AVFormatContext* fmt, const AVStream* st, int64_t frame_ticks) {
	const double tick = av_q2d(st->time_base);
	if (!rounds_its_ticks(fmt)) return tick;
	const int rate = st->codecpar->sample_rate;
	if (rate <= 0 || frame_ticks <= 0) return tick;
	const double samples = 256 * std::round((double)frame_ticks * tick * rate / 256);
	const double exact = samples / rate / (double)frame_ticks;
	return samples > 0 && std::abs(exact / tick - 1) < 0.002 ? exact : tick;
}

}  // namespace arietta
