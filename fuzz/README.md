<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Fuzzing

Each target hands libFuzzer's inputs to one of Arietta's readers or parsers: whatever a file,
a disc image, a device on the network or a phone can send. The targets are built with clang,
with the address and undefined-behaviour sanitizers on the code under test too.

```bash
tools/fuzz.sh /tmp/arietta-fuzz 300            # every target for five minutes
JOBS=4 tools/fuzz.sh /tmp/arietta-fuzz 600 sacd dst
```

The script makes the build folder if it is not there, writes a first corpus for each target
from what the tests build (`fuzz-seeds`: DSDIFF and SACD images with plain and DST audio, DSF,
FLAC with tags, Dolby and DTS frames from FFmpeg's encoders, DTS carried in PCM, a UPnP
description, cue sheets, playlists, lyrics, equaliser profiles, rules, the helpers' answers),
and runs each target at
the lowest priority. What makes a target crash, hang or use too much memory is kept in
`BUILD/found/TARGET/`; run the target on that file to see the fault
(`BUILD/fuzz/fuzz-xml BUILD/found/xml/crash-...`). The inputs it found worth keeping stay in
`BUILD/corpus/TARGET/` for the next run.

| Target | What it reads |
|---|---|
| `http` | request and answer heads, chunked bodies, addresses |
| `xml` | descriptions and answers of players on the network, the kinds of audio they take |
| `radio` | station files (`.pls`), what a station says it plays (`StreamTitle`), its `icy-` lines, names made from addresses |
| `cue`, `m3u`, `lyrics`, `eq`, `text_in`, `query` | cue sheets, playlists, lyrics, equaliser profiles, text in old encodings, the rule language |
| `bitstream` | Dolby and DTS frames laid into bursts for a receiver; a receiver's description (ELD) |
| `carried` | DTS and bursts carried in the samples of a PCM file, and a WAV file read for such samples by its own reader |
| `dst` | DST frames |
| `dsf` | DSF files |
| `sacd` | SACD images and DSDIFF files, plain and DST, and the texts of a disc |
| `flac` | FLAC blocks as the tag writer reads and rewrites them, and the walk over them to the cue sheet block (an ID3 tag in front passed over) |
| `tag_texts` | the texts of a file's tags as the tag writer reads them beside TagLib: INFO lists, ID3v2, Vorbis comments, APE tags, MP4's atoms |
| `correction` | correction filters (WAV) |
| `probe` | the answers of the scanner's helper processes (which read untrusted files with FFmpeg and TagLib) |
| `players` | other players' records: Rhythmbox's files, iTunes' and MusicBee's list, addresses, databases read as Strawberry's, Clementine's, Kodi's or MPD's |
| `game_music` | game music (NSF, SPC, VGM and the rest), through Game Music Emu: the first byte says which kind |

Readers that go through FFmpeg or TagLib are not fuzzed here: those libraries are fuzzed by
their own projects (OSS-Fuzz), and the library's scanner reads files with them in helper
processes, so that a file that makes one of them crash costs a helper, not the program.

**Game Music Emu is fuzzed here**, since no other project does. Linked as the system has it, its
own code is not instrumented and only a crash or a hang shows; for the sanitizers to see into
it, build it from its source with the same flags, as a static library, and point the fuzz
build at it when that is first made:

```bash
flags="-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -g -O1"
CC=clang CXX=clang++ cmake -S libgme-0.6.6 -B /tmp/gme-build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" -DGME_BUILD_SHARED=OFF -DGME_BUILD_STATIC=ON \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DGME_BUILD_TESTING=OFF -DGME_BUILD_EXAMPLES=OFF \
  -DCMAKE_INSTALL_PREFIX=/tmp/gme && ninja -C /tmp/gme-build install
sed -i 's/^Libs: \(.*\)$/Libs: \1 -lz -lstdc++/' /tmp/gme/lib/pkgconfig/libgme.pc   # a static library's own needs
PKG_CONFIG_PATH=/tmp/gme/lib/pkgconfig tools/fuzz.sh /tmp/arietta-fuzz-gme 600 game_music
```

The target drives the emulator in its own process (`game_songs_here`, `open_game_music_here`):
the player runs it in a helper (`arietta-probe --game-music`), which is there because of what
this target found in its first ten minutes (faults of libgme's own, listed in
`docs/development.md` under "Game music"). A fault inside libgme is not ours to fix; what the
fuzzer can still find of ours is in the reading of names and the pieces around it.

When a fault is fixed, the input that showed it (or a smaller one made by hand) goes into a
test in `tests/`, so that it stays fixed without the fuzzer.
