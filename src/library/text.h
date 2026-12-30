// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Comparing names the way a listener does: "Björk" is "bjork", "The Beatles" sorts under B,
// "Symphony No. 2" comes before "Symphony No. 10".
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

// A name without what does not matter when names are compared: small letters, no accents, signs
// and runs of spaces as one space, none at the ends. "Sigur Rós" and "SIGUR ROS" fold to the
// same text. Scripts without capitals and accents come through unchanged.
std::string fold(std::string_view text);

// Names compared by capitals and accents alone, the signs in them kept: "c#" is not "c".
std::string fold_keeping_signs(std::string_view text);

// The key a list is ordered by: folded, without a leading "the", and with numbers padded so that
// they sort by value. Give the file's own sort name instead of the name where it has one.
std::string sort_key(std::string_view text);

// The words of a text, folded.
std::vector<std::string> fold_words(std::string_view text);

// Whether a code point belongs to a script written without spaces between its words: Chinese,
// Japanese (kanji and both kana), Thai, Lao, Khmer, Myanmar and the Tai scripts. Korean is
// written with spaces, and is not one of them.
bool written_without_spaces(uint32_t code);
// Whether a text holds such a letter.
bool has_unspaced_letters(std::string_view text);

// A folded text as the search index holds it (Library::search): every letter of a script
// written without spaces stands apart as a word of its own, so that a search finds "事変" inside
// "東京事変" and "สวัสดี" inside a line of Thai, when it asks for those letters side by side in
// that order. Other text is left as it is; given its own result again, it changes nothing.
std::string search_words(std::string_view folded);

}  // namespace arietta
