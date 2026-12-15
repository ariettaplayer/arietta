<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Contributing

Thank you for wanting to help. Bug reports about sound devices are especially welcome: put the
report about the device into it (in the app, Settings → Output → "report about the one in use",
or `arietta-play --report` with the output's `--target` or `--direct`). It names your system and
your sound devices, never your music or your computer.

## Building and testing

```bash
cmake -S . -B build -G Ninja && ninja -C build
./build/arietta-tests
./build/arietta-app-tests                      # the app without its window (built with Qt)
python3 tests/pw_integration.py build/arietta-play     # the outputs, in a private PipeWire
```

The integration test starts a PipeWire of its own with no sound device, so it makes no sound and
does not touch your desktop's audio. The sanitizers, after changing a decoder or a reader:

```bash
cmake -S . -B /tmp/arietta-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -O1" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined,float-cast-overflow" &&
  ninja -C /tmp/arietta-asan && /tmp/arietta-asan/arietta-tests
```

The fuzzers: `tools/fuzz.sh /tmp/arietta-fuzz 300 [TARGET...]` builds them with clang and runs
each for so many seconds (`fuzz/README.md` says what each one reads).

## Rules the code keeps

- **Tests make no sound.** They use the silent modes of the programs, a private sound system, or
  stand-in devices (`tests/fake_alsa_device.cpp`). Anything audible is for a person at the
  machine to start, with the volume down.
- **No recordings in the repository**, not even a single frame: tests build their own material
  (`tests/test_files.h`, `tests/dst_test_encoder.h`, `tests/sacd_test_image.h`).
- Nothing is done to the samples on the bit-perfect path, and whatever is done anywhere else is
  named in the signal path. DSD is never converted silently.
- After changing a reader, a parser or what listens on the network, run the sanitizers and the
  fuzzers for it (above), and turn every fault into a test.
- `reuse lint` stays clean: every new file of ours starts with two lines,
  `SPDX-FileCopyrightText: 2026 Arietta contributors` and `SPDX-License-Identifier: GPL-3.0-or-later`.
- Code from elsewhere goes into `third_party/` with its licence, and every change to it is
  listed in the README.
- It builds without warnings under `-Wall -Wextra`, with GCC 14 and later.
- **Every word the window shows is marked for translation** (`qsTr()` in QML, `tr()` in the app's
  C++), and everything that can be clicked can be done with the keys and says what it is to a
  screen reader: use `Press.qml` (or say in a `// keys:` comment above a `MouseArea` which keys
  do the same). `Window.*` in `tests/test_window.cpp` checks both.

## A language of your own

The window's words are in `translations/arietta_<code>.ts` (Qt Linguist's files). For a new
language: add `translations/arietta_<code>.ts` to `TS_FILES` in `CMakeLists.txt`, run
`ninja -C build update_translations` (it writes the file with every text), translate it with Qt
Linguist (`linguist translations/arietta_<code>.ts`) or any editor of such files, and build: the
language is then offered under Settings → General → "The window". The desktop entry's words are
translated there too (`packaging/io.github.ariettaplayer.Arietta.desktop.in`: a line with `[<code>]`
for each that has words). Texts with `%n` have a form for each
number the language counts differently; `%1`, `%2` are what is put in and must stay. The words
of the sound engine (the signal path, its notices), the command-line programs and the phone's
page are English for now.
