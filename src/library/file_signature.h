// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a file's bytes are, cheaply, so that a file found in another place can be told for the one that
// went away (scanner.h) without reading it whole: a hard disk needs as long to get to a place as to read a
// megabyte there, and a first scan pays that for every file.
//
// The fifth kind (since 2026-12-26) is of the music alone, so that a tagger that writes other names into a file, longer or
// shorter ones, leaves it as it is:
// - FLAC: its head's own MD5 of all its samples, with their number and form. Nothing says more of a
//   recording, and it costs nothing, the head being read anyway. (Not where the encoder left it out.)
// - Else the length of the music, for samples their form (channels, rate, bits), and pieces of the music. Of compressed music 16 KiB at three places, a quarter, half and three
//   quarters of the way through: a compressed passage is the same bytes at the same place in two files only where
//   everything before it was the same as well. Of samples (WAV, AIFF, DSD) sixteen pieces of 4 KiB spread evenly over
//   it, so that two recordings that differ in any stretch of a tenth of them differ here. Of little music all.
// Where the music lies the file says itself: MP4's mdat (all of them, one behind the other, in a file written in fragments), a FLAC's
// first frame, a WAV's data, MPEG audio less the tags at its ends, Ogg's pages behind its heads (less their numbers and sums, which change with the heads and with who writes them), ASF's data. A picture
// can be most of a file, and is the same in every track of an album. Where that is not known (Matroska, disc images), the
// size of the file and places between its first and last 64 KiB are taken, and the signature is not strong unless the file
// is larger than any picture.
//
// **A signature says less where the music does**: pieces of silence (few different bytes) are alike in
// any two recordings that are silent there. `strong` is false where fewer than a quarter of the pieces are
// more than that, or where it is not known that they are music; the scanner then wants more than the signature (scanner.cpp).
// One of the fifth kind says so itself, by a "?" at its end.
//
// Libraries hold signatures of the older kinds for files read before; the scanner makes one of that kind of
// a new file where it is to be compared with such. The first kind (0.6.0 and 0.6.1) took the sixteen pieces of
// every file. The second and third (previews of a day each, never released) took the middle alone, then
// the middle and a place near the beginning: two recordings with the same passages there were one, so they
// are never strong. The fourth (until 1.0.0) took what the fifth takes, but with the size of the whole file, in Ogg and ASF at places
// counted from the file's beginning, and of a file under 192 KiB all of it. Its size being known, it can be made of a
// file whose tags have another length since: `as_size`.
#include <cstdint>
#include <string>
#include <vector>

namespace arietta {

inline constexpr int kSignatureKind = 5;

struct FileSignature {
	std::string text;              // "s5:" (or "s1:" to "s4:" for the older kinds) and 32 hexadecimal figures; empty where the file cannot be read
	bool strong = false;           // the same signature is the same music, not the same silence
	bool certain = true;           // and another one is other music (not where the tags are in it, as in an older kind's of a small file, nor
	                               // where an Ogg or ASF file is taken as one of another size: its pages can be numbered anew as its heads grow)
};

// `as_size` (kind 4 only): as if the file were of this size with the same music in it, its tags being longer or shorter by the
// difference. Empty where that cannot be said.
FileSignature sign_file(const std::string& path, int kind = kSignatureKind, int64_t as_size = -1);
std::string file_signature(const std::string& path, int kind = kSignatureKind);
// What the signature was when only so many bytes of the file were there yet.
std::string signature_of_beginning(const std::string& path, int64_t size, int kind = kSignatureKind);
// Of the fourth kind, as if the file were of each of these sizes: read once for all of them.
std::vector<FileSignature> sign_file_as(const std::string& path, const std::vector<int64_t>& sizes);
// A file of an older kind's signature that is smaller than this was signed whole, its tags with it: of such a one written to since, nobody can say by its
// signature whether its music is the same.
inline constexpr int64_t kSignedWhole = 192 * 1024;
// Of which kind a signature kept in a library is, to compare with one of the same kind.
inline int signature_kind(const std::string& signature) {
	return signature.size() > 3 && signature[0] == 's' && signature[2] == ':' && signature[1] >= '1' && signature[1] < '0' + kSignatureKind ? signature[1] - '0' : kSignatureKind;
}
// The size the file had when one of the fourth kind was made of it, where the library keeps that behind it since it knows the
// file with another size by now (Library::store): taken off. -1: there is none.
int64_t take_signed_size(std::string& signature);
// Whether one of the fifth kind is strong, which it says itself (one of an older kind does not).
inline bool strong_signature(const std::string& signature) { return signature.starts_with("s5:") && !signature.ends_with("?"); }

}  // namespace arietta
