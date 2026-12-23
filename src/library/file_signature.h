// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a file's bytes are, cheaply, so that a file found in another place can be told for the one that
// went away (scanner.h) without reading it whole: a hard disk needs as long to get to a place as to read a
// megabyte there, and a first scan pays that for every file.
//
// The fourth kind (since 2026-12-23), by what the file is:
// - FLAC: its head's own MD5 of all its samples, with their number and form. Nothing says more of a
//   recording, and it costs nothing, the head being read anyway. (Not where the encoder left it out.)
// - Other compressed files: 16 KiB at three places, a quarter, half and three quarters of the way through their music. A compressed passage is the same bytes at the same place in two files only where
//   everything before it was the same as well.
// - All else (WAV, AIFF, DSD, disc images): sixteen pieces of 4 KiB spread evenly over their
//   music, so that two recordings that differ in any stretch of a tenth of them differ here.
// - A file under 192 KiB: all of it.
// Where the music lies the file says itself (MP4's mdat, a FLAC's first frame, a WAV's data, MPEG audio less the tags at
// its ends): a picture can be most of a file, and is the same in every track of an album. Where that is not known (Ogg,
// ASF, Matroska), places between the first and last 64 KiB are taken, and the signature is not strong.
// Tags lie outside the music, so a tag changed in its room (a tagger that keeps the file's size and time)
// leaves the digest as it is, and the music decides it.
//
// **A signature says less where the music does**: pieces of silence (few different bytes) are alike in
// any two recordings that are silent there. `strong` is false where fewer than a quarter of the pieces are
// more than that, or where it is not known that they are music; the scanner then wants more than the signature (scanner.cpp).
//
// Libraries hold signatures of the older kinds for files read before; the scanner makes one of that kind of
// a new file where it is to be compared with such. The first kind (0.6.0 and 0.6.1) took the sixteen pieces of
// every file. The second and third (previews of a day each, never released) took the middle alone, then
// the middle and a place near the beginning: two recordings with the same passages there were one, so they
// are never strong.
#include <string>

namespace arietta {

inline constexpr int kSignatureKind = 4;

struct FileSignature {
	std::string text;              // "s4:" (or "s1:", "s2:", "s3:" for the older kinds) and 32 hexadecimal figures; empty where the file cannot be read
	bool strong = false;           // the same signature and size are the same music, not the same silence
};

FileSignature sign_file(const std::string& path, int kind = kSignatureKind);
std::string file_signature(const std::string& path, int kind = kSignatureKind);
// Of which kind a signature kept in a library is, to compare with one of the same kind.
inline int signature_kind(const std::string& signature) {
	return signature.size() > 3 && signature[0] == 's' && signature[2] == ':' && signature[1] >= '1' && signature[1] <= '3' ? signature[1] - '0' : kSignatureKind;
}

}  // namespace arietta
