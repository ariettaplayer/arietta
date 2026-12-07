// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A track as the stream its file holds, not decoded: for a receiver that decodes it itself
// (bitstream.h). The file is read by FFmpeg's readers of containers (the stream may sit in an
// MP4, a Matroska file, or be a file of nothing but frames); the frames are laid into bursts here.
#include <memory>

#include "engine/source.h"

namespace arietta {

// The track `ref` as its coded stream. `decoded` is the same track opened the ordinary way: it
// says what the stream is (Source::coded_stream), and its names and length are taken over.
// `as`: the coding to hand over, where it is not the stream's own (DTS for the core of DTS-HD,
// for a receiver that takes DTS and not DTS-HD). The first frames are read before it returns,
// and must be what `decoded` said. Throws SourceError if the file holds no such stream or it
// cannot be carried.
std::unique_ptr<Source> open_bitstream(const TrackRef& ref, const Source& decoded, Coding as = Coding::None);

}  // namespace arietta
