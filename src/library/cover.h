// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reading an album's picture: the image file the library chose for it, or the picture inside one
// of its audio files.
#include <string>

#include "library/library.h"
#include "library/tags.h"

namespace arietta {

// False if the album has no picture or it cannot be read. Of several pictures inside a file the
// front cover is taken, otherwise the first.
bool load_cover(const AlbumRow& album, Picture& out);

// The picture inside an audio file, chosen the same way.
bool load_embedded_picture(const std::string& audio_file, Picture& out);

}  // namespace arietta
