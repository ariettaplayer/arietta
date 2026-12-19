// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a file's bytes are, cheaply: a digest of its size and of pieces of it, so that a file found
// in another place can be told for the one that went away (scanner.h) without reading it whole.
//
// The pieces lie between the file's first and last 64 KiB, where tags are kept (ID3, FLAC's
// blocks, APE): a tag changed in its room (a tagger that keeps the file's size and time) leaves
// the digest as it is, and the music decides it. Sixteen pieces of 4 KiB spread evenly over that
// stretch, so recordings of one length that begin and end in the same silence still differ; a
// file too small for that is taken whole. Two files that differ only between the pieces have the
// same digest: the scanner believes it only together with the same size and the same time or name.
#include <string>

namespace arietta {

// "s1:" and 32 hexadecimal figures; empty where the file cannot be read.
std::string file_signature(const std::string& path);

}  // namespace arietta
