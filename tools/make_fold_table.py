#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes src/library/fold_table.inc: what each character becomes when names are compared.

Two names are "the same" for search, for telling artists apart and for sorting if they differ only
in capitals, in accents or in how a letter is written (ligatures, wide forms): "Björk" and "bjork",
"Sigur Rós" and "sigur ros", "Ｑｕｅｅｎ" and "queen". This script takes the rules from the Unicode
data that comes with Python and writes them as a table, so that the player needs no Unicode
library for it.

    python3 tools/make_fold_table.py > src/library/fold_table.inc
"""
import sys
import unicodedata

# Letters that Unicode does not take apart, with what people type for them.
SPECIAL = {
    'ß': 'ss', 'ẞ': 'ss', 'æ': 'ae', 'Æ': 'ae', 'œ': 'oe', 'Œ': 'oe', 'ø': 'o', 'Ø': 'o', 'đ': 'd', 'Đ': 'd', 'ð': 'd', 'Ð': 'd',
    'þ': 'th', 'Þ': 'th', 'ł': 'l', 'Ł': 'l', 'ħ': 'h', 'Ħ': 'h', 'ı': 'i', 'ĸ': 'k', 'ŋ': 'n', 'Ŋ': 'n', 'ŧ': 't', 'Ŧ': 't',
    'ƒ': 'f', 'ǝ': 'e', 'ə': 'e', 'Ə': 'e',
}


def folded(ch):
    if ch in SPECIAL:
        return SPECIAL[ch]
    category = unicodedata.category(ch)
    if category[0] in 'PZC' or category in ('Sk', 'Sm', 'So', 'Sc'):
        return ' '                                    # punctuation, spaces, signs: where words end
    out = []
    for part in unicodedata.normalize('NFKD', ch):
        if unicodedata.category(part) in ('Mn', 'Mc', 'Me'):
            continue                                  # accents
        part = SPECIAL.get(part, part)
        for c in part.casefold():
            c = SPECIAL.get(c, c)
            if unicodedata.category(c) in ('Mn', 'Mc', 'Me'):
                continue
            out.append(' ' if unicodedata.category(c)[0] in 'PZC' else c)
    return ''.join(out)


def main():
    ranges = list(range(0x80, 0x2190)) + list(range(0x2C00, 0x2E80)) + list(range(0x3000, 0x3040)) + \
        list(range(0xA640, 0xA7FF)) + list(range(0xFB00, 0xFB07)) + list(range(0xFE30, 0xFE70)) + list(range(0xFF00, 0xFFEF))
    entries = []
    for cp in ranges:
        ch = chr(cp)
        if unicodedata.category(ch) == 'Cn':
            continue
        to = folded(ch)
        if to != ch:
            entries.append((cp, to))
    # The two lines every file of the project starts with, put together here so that the tool
    # that checks them does not take this script's text for a second, broken notice.
    # The table is drawn from the Unicode Character Database, whose licence asks for its notice.
    print('// SPDX-' + 'FileCopyrightText: 2026 Arietta contributors')
    print('// SPDX-' + 'FileCopyrightText: 1991-2020 Unicode, Inc.')
    print('// SPDX-' + 'License-Identifier: GPL-3.0-or-later AND Unicode-DFS-2016')
    print('// Made by tools/make_fold_table.py from the Unicode data of Python %s (Unicode %s). Do not edit.' %
          ('.'.join(map(str, sys.version_info[:2])), unicodedata.unidata_version))
    print('// Code point, and what it becomes (UTF-8; empty: it goes away), in rising order of code points.')
    for cp, to in entries:
        data = ''.join('\\x%02x' % b for b in to.encode('utf-8'))
        print('{0x%04X, "%s"},' % (cp, data))


if __name__ == '__main__':
    main()
