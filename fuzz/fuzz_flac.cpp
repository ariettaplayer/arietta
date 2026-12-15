// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// FLAC files as the tag writer reads them (its own reading of the blocks before the audio) and
// rewrites their comments, and as the player looks for their cue sheet block (the walk over the
// blocks to it, an ID3 tag in front passed over).
#include "engine/cue.h"
#include "library/flac_tags.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string path = fuzz::as_file(".flac", data, size);
	FlacBlocks blocks;
	read_flac_blocks(path, blocks);
	CueSheet sheet;
	read_flac_cue_block(path, sheet);
	const std::string written = fuzz::as_file(".flac", nullptr, 0, 1);
	const std::vector<FlacEdit> edits = {{"TITLE", {"A title"}}, {"ARTIST", {"One", "Two"}}};
	if (rewrite_flac_comments(path, written, edits)) only_comments_differ(path, written, edits);
	return 0;
}
