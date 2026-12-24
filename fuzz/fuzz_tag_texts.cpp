// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The texts of a file's tags as the tag writer reads them beside TagLib (library/tag_texts.h): WAV's
// lists, ID3v2 tags wherever they lie, Vorbis comments, APE tags, MP4's atoms. The kind is told by
// the file's first bytes.
#include "library/tag_texts.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	std::vector<TagText> texts;
	std::string problem;
	read_tag_texts(fuzz::as_file(".bin", data, size), texts, &problem);
	return 0;
}
