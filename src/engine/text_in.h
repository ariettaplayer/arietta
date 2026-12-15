// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Text from files that may be older than UTF-8, or from another system: cue sheets, playlists,
// lyrics. What comes out is always UTF-8.
//
// In this order:
// - a mark at the start says UTF-8 or UTF-16 (either byte order); UTF-16 without a mark is
//   known by its zero bytes;
// - text that is valid UTF-8 is that;
// - where the build has a detector of encodings (uchardet, optional), it is asked, and believed
//   only when it names an encoding of Chinese, Japanese or Korean or of a script other than
//   the Latin one (Cyrillic, Greek, Hebrew, Arabic, Thai), when the bytes above ASCII mostly
//   stand together as they do in such text, and when the text converts without a fault;
// - everything else is Windows-1252, the Western European code page.
//
// Why the detector is not believed about Latin text: measured on made-up lines in nine
// Western languages, it took Spanish, Italian, Dutch and English with typographic quotes for
// Central European or old Mac and DOS code pages again and again, also with ten and more
// accented letters to go by. Wrong letters in text that was read rightly before would be the
// price of right letters in Central European files, which therefore still come out with
// some wrong letters (č as è), as they always did.
//
// **Text that names files has better evidence than any detector: the files.** A cue sheet or
// a playlist written in a code page of its day names files that are on the disk under
// their names in Unicode. Where the reading arrived at as above leaves some of them
// unfound, the text is read in each of the other code pages in turn, and the reading under
// which the most of its files are there is the right one: a wrong code page does not make
// up the name of a file that exists. This is what reads a Central European playlist
// rightly, and it needs no detector (only the system's converter, iconv).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

std::string text_to_utf8(std::string_view bytes);

// For text that names files. `named`: the files a reading of the text names, as full paths.
using NamedFiles = std::function<std::vector<std::string>(const std::string& reading)>;
std::string text_to_utf8(std::string_view bytes, const NamedFiles& named);

// Well-formed UTF-8: no overlong forms, no halves of UTF-16 pairs, nothing beyond U+10FFFF.
bool valid_utf8(std::string_view text);
// How many bytes the UTF-8 character at text[i] has, or 0 where no well-formed one begins there.
size_t utf8_length(std::string_view text, size_t i);
// Windows-1252 as UTF-8.
std::string western_to_utf8(std::string_view text);

}  // namespace arietta
