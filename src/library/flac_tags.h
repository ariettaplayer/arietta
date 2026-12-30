// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The comments of a FLAC file changed, and nothing else: our own writing of the one block
// that holds them.
//
// TagLib writes this block too, but not as it finds it: it writes every name in capitals and
// puts the entries in the order of the alphabet. To a reader that follows the rules both mean
// nothing; but a file that comes back with all its tags rearranged because one title was put
// right has been tidied, which nobody asked for. Here an entry that is not being changed
// stays where it is, letter for letter, and so does every other block of the file (pictures,
// the table of places to seek to, a program's own blocks), and the audio behind them.
//
// How a FLAC file is put together, as far as this needs it: the four letters "fLaC" (after an
// ID3v2 tag, if some program put one in front), then blocks, each with a byte for its kind
// (the highest bit set on the last one), three bytes for its length, and its content; then
// the audio to the end of the file. Kind 4 is the comments: the encoder's name, then entries
// "NAME=value", each with its length in front (four bytes, lowest first); kind 1 is padding,
// room left so that tags can grow without the audio having to move.
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace arietta {

// A comment that is to be another: its name (compared without regard to capitals) and its
// values, one entry each; none: every entry of that name goes.
using FlacEdit = std::pair<std::string, std::vector<std::string>>;

// Writes `to` as `from` with these comments changed. The new entries stand where the first
// old one of their name stood, or at the end. If the block grows, room is taken from the
// file's padding where there is enough (the audio then stays at its place in the file); if it
// shrinks, the padding grows. `to` may exist: its content is replaced, the file itself
// (rights, owner) stays. False, and why, if `from` is not a FLAC file this can be done to;
// `to` is then as it was.
bool rewrite_flac_comments(const std::string& from, const std::string& to, const std::vector<FlacEdit>& edits, std::string* problem = nullptr);
// The same into a file that is open: all it holds is written anew.
bool rewrite_flac_comments(const std::string& from, std::FILE* to, const std::vector<FlacEdit>& edits, std::string* problem = nullptr);

// A FLAC file's blocks as they lie in the file, for checking one file against another.
struct FlacBlocks {
	struct Block {
		unsigned kind = 0;
		std::vector<uint8_t> content;
	};
	std::vector<uint8_t> front;                    // what stands before "fLaC" (a tag some program put there)
	std::vector<Block> blocks;
	uint64_t audio_at = 0;                         // where the audio begins
	// The comments, if there is such a block: the encoder's name and the entries as written.
	bool has_comments = false;
	std::string vendor;
	std::vector<std::string> comments;
};
bool read_flac_blocks(const std::string& path, FlacBlocks& out, std::string* problem = nullptr);

// Whether `after` is `before` with nothing changed but these comments: every other entry in
// its place, every other block the same bytes, the audio the same bytes to the end of the
// file. `problem` says what is not so.
bool only_comments_differ(const std::string& before, const std::string& after, const std::vector<FlacEdit>& edits, std::string* problem = nullptr);

}  // namespace arietta
