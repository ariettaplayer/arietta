<picture>
  <source media="(prefers-color-scheme: dark)" srcset="branding/logo/arietta-logotype-on-dark.svg">
  <img src="branding/logo/arietta-logotype.svg" alt="Arietta" width="360">
</picture>

# Arietta

A music player for Linux and Windows that plays your music untouched, from MP3 to hi-res and
DSD, and shows you what happens to the sound on its way to your speakers.

**Status:** 1.0.0 (December 2026).

![Now playing: an album of a made-up collection, bit-perfect to a USB DAC](docs/screenshots/now.png)

| | |
|---|---|
| ![Neon Boulevard: a street at dusk whose windows light up with the music](docs/screenshots/boulevard.png) | ![VU meters, left and right](docs/screenshots/meters.png) |
| ![Constellation: the notes being played, joined into their chord](docs/screenshots/constellation.png) | ![The albums, each with its format on the cover](docs/screenshots/albums.png) |

More pictures: [every track as a table](docs/screenshots/tracks.png), [the light look](docs/screenshots/light.png),
[Vinyl](docs/screenshots/vinyl.png), [Neon Harbour](docs/screenshots/harbour.png), [Spectral landscape](docs/screenshots/landscape.png).
[Measurements](docs/measurements/README.md) of resampling, DSD conversion, dither, equalisation and peaks between samples.

Arietta is free and made by one person. If it is worth something to you,
[support it on Liberapay](https://liberapay.com/aposhtol/donate).

[![Arietta on AlternativeTo](https://alternativeto.net/static/badges/badge-compact-dark.svg)](https://alternativeto.net/software/arietta/about/)

## What it does

- **Plays your music untouched.** With the volume at full and nothing switched on, your DAC or
  sound card gets the file's own samples, bit for bit: through PipeWire, or straight to the device
  (on Windows through WASAPI, or the device's own ASIO® driver).
- **Shows the proof.** The line under the seek bar says "bit-perfect" only when Arietta has
  checked that nothing changes the sound on its way. Otherwise it names what does: a volume, a
  resampler, another program on the same device. A self-test plays a quiet pattern through the
  output and records it back (from PipeWire's monitor, or an input cabled to the device) to show
  that every sample arrives as sent, or what became of it.
- **Gapless.** Albums that run on play without a break, a pop or a missing sample, also where a
  cue sheet divides one file.
- **SACD images without extras.** Open an .iso like any other album: stereo or multichannel area,
  DST-compressed ones too, with the disc's own titles where it has them.
- **Plays what you have:** FLAC, ALAC, WAV, AIFF, WavPack, APE, MP3, AAC, Ogg, Opus and more;
  DSD (DSF, DSDIFF, DST, SACD images) as native DSD, as DSD over PCM, or converted by its own
  filter where the device takes no DSD (and, if you like, made into DSD again where the volume or
  the equaliser has to change it); audio CDs; internet radio; your own Jellyfin or
  Subsonic server (Navidrome and the like); cue sheets and playlists;
  audio from some unencrypted DVD images and Blu-ray folders (experimental);
  tracker modules and the music of game consoles (NSF, SPC, VGM and more).
- **Rips CDs exactly:** checked against AccurateRip and the CUETools database, read again with
  the drive's cache emptied wherever they cannot vouch for a track, the drive's offset found on
  the disc itself, damage the database's parity can mend put right (the whole disc, or track by
  track where a scratch is too much for the whole), with a cue sheet and a log.
- **Surround for your receiver:** on Linux, Dolby Digital, Dolby Atmos, TrueHD, DTS and DTS-HD go
  over HDMI as the file has them, for the receiver to decode. Everywhere, surround music plays in
  the channels your device has, or mixed to stereo.
- **A library that looks after itself:** it watches your folders and finds moved and renamed
  files, with smart playlists, ratings, your own notes on albums and tracks, lyrics, listening
  statistics (to ListenBrainz or Last.fm if you like), and classical music by
  composer and work, each work with its recordings. Ratings, play counts and
  playlists can be taken over from another player. Albums and playlists can be written as FLAC,
  ALAC, WAV, Opus, AAC or MP3 for a phone or a car, with their names and pictures, and a card
  or folder kept in step with a playlist.
- **More when you want it:** equal loudness, an equaliser that reads AutoEq profiles or looks one
  up by your headphones' name, crossfeed for headphones, room correction, upsampling, PCM
  converted to DSD, another speed or pitch, crossfades between tracks. All are experimental, off
  by default, and named on the line under the seek bar when at work.
- **To the rest of the house:** a network player (UPnP/DLNA), a Chromecast or anything with
  Google Cast built in, an AirPlay receiver: Arietta plays, the device sounds. Or an endpoint of
  Arietta's own (`arietta-endpoint`) on a computer beside a DAC: bit-perfect over the network,
  every piece checked on arrival, with the way to that DAC on the line under the seek bar.
- **Pictures of the music:** the stereo picture, spectrum, meters, a spectral landscape, the
  notes being played and more, on the whole screen or in a window of their own.
- **At home on your desktop:** media keys, notifications, a remote page for your phone's browser,
  keyboard navigation and screen reader support in English, German and Croatian.

## Privacy

No account, no telemetry. Arietta goes online only for something you do: looking an album up
(MusicBrainz), asking for missing covers (album titles and artists go to MusicBrainz,
release IDs to the Cover Art Archive), putting in a CD (to find its names), ripping a CD (AccurateRip and the CUETools
database are asked by its table of contents), playing or searching for a radio station, looking
up the words of a song (LRCLIB, by its title, artist, album and length), looking up a profile for
your headphones (the AutoEq project's list on GitHub, searched on your computer), playing from a server of
your own once you add it, and asking GitHub about updates when you enable checks or press
"Look now". If you connect ListenBrainz or Last.fm in Settings, General, Arietta sends track
details to each service you connect, including what is playing now. Listens queued while
offline are sent later. Last.fm requires a build with an API key. Service by service, and what stays
on your computer: [the privacy policy](https://ariettaplayer.github.io/privacy.html).

## Install

On any distribution, as a Flatpak from Arietta's own repository (updates come with your other
Flatpaks; it runs on Flathub's KDE runtime):
```bash
flatpak install --user https://ariettaplayer.github.io/flatpak/io.github.ariettaplayer.Arietta.flatpakref
```
The Flatpak is given wide access, as a player of this kind needs it: every device (native DSD to
a DAC, Dolby and DTS to a receiver, the CD drive), your files wherever they are, and the network.
It is no sandbox for Arietta.

Each release's page also has packages for Debian 13 and Ubuntu 26.04 (`sudo apt install
./FILE.deb`; no updates).

On Windows 10 (version 1903 or later) and 11, 64-bit: the installer from the latest release's
page (`arietta-VERSION-windows-setup.exe`), for you alone, no administrator needed. It is not
signed yet, so Windows says it does not know it: "More info", then "Run anyway". The release's
page also has the same as a folder that runs where it is unpacked (`...-windows.zip`).

To check a download: a release's page lists the SHA-256 sums of its files in `SHA256SUMS`, signed
(`SHA256SUMS.asc`) with the key of Arietta's Flatpak repository,
[arietta.gpg](https://ariettaplayer.github.io/flatpak/arietta.gpg) (its fingerprint is
`6F62 029E 4590 5F65 BC7A  F1DA CDE1 42DA 4206 CAFA`):
```bash
gpg --import arietta.gpg && gpg --verify SHA256SUMS.asc SHA256SUMS
sha256sum --check --ignore-missing SHA256SUMS
```

Elsewhere, build it (a few minutes). It needs CMake, Ninja, GCC with C++23, PipeWire, ALSA,
FFmpeg 7.1+, TagLib 2+, SQLite 3.35+ and, for the window, Qt 6.8+; uchardet (old text encodings),
libcdio (audio CDs), Game Music Emu (game music), Rubber Band (speed and pitch) and OpenSSL 3
(Google Cast) are optional. Debian 13, Ubuntu 26.04, Fedora 44 and Arch have all of it;
older releases lack TagLib 2 or a recent enough Qt.
```bash
# Debian 13, Ubuntu 26.04
sudo apt install build-essential cmake ninja-build pkg-config libpipewire-0.3-dev libasound2-dev \
  libsystemd-dev libavformat-dev libavcodec-dev libavutil-dev libtag-dev libsqlite3-dev \
  libuchardet-dev libcdio-dev libgme-dev librubberband-dev libssl-dev \
  qt6-base-dev qt6-base-private-dev qt6-declarative-dev qt6-declarative-dev-tools qt6-shadertools-dev \
  qt6-svg-dev qt6-svg-plugins qt6-tools-dev qt6-l10n-tools qml6-module-qtquick \
  qml6-module-qtquick-controls qml6-module-qtquick-layouts qml6-module-qtquick-window \
  qml6-module-qtquick-dialogs qml6-module-qtquick-effects qml6-module-qtquick-shapes qml6-module-qtquick-templates qml6-module-qtqml-workerscript
# Fedora 44 (its ffmpeg-free has no Dolby Digital Plus: RPM Fusion's FFmpeg has)
sudo dnf install gcc-c++ cmake ninja-build pipewire-devel alsa-lib-devel systemd-devel \
  ffmpeg-free-devel taglib-devel sqlite-devel uchardet-devel libcdio-devel game-music-emu-devel rubberband-devel openssl-devel \
  qt6-qtbase-devel qt6-qtbase-private-devel qt6-qtdeclarative-devel qt6-qtshadertools-devel qt6-qtsvg-devel \
  qt6-qttools-devel qt6-linguist
# Arch and its derivatives
sudo pacman -S --needed base-devel cmake ninja pipewire alsa-lib ffmpeg taglib sqlite uchardet \
  libcdio libgme rubberband openssl qt6-base qt6-declarative qt6-shadertools qt6-svg qt6-tools

git clone https://github.com/ariettaplayer/arietta && cd arietta
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && ninja -C build
cmake --install build --prefix ~/.local       # into your menus and "Open with" lists
xargs rm < build/install_manifest.txt         # to remove it again
```

## Use

```bash
arietta                                  # the window; the first start asks where your music is
arietta FILE... | FOLDER | LIST.m3u      # play that now (--queue: add it to the end)
arietta --play-pause | --next | --previous | --stop | --quit    # control the one running
arietta --seek +10 | --volume down | --rate 4 | --speed faster | --what | --list-queue   # and more: arietta --help
arietta --move 3,1 | --remove 2 | --what --json             # the queue changed; answers as JSON for scripts
arietta-play FILE...                     # play in the terminal (arietta-play --help for more)
arietta-library --help                   # the library from the command line
arietta-endpoint --direct usb            # beside a DAC: an endpoint for Arietta elsewhere
arietta-play --endpoint HOST --pair 123456 FILE...   # play to it (its figures, the first time)
arietta-play --asio DRIVER FILE...       # Windows: through an ASIO driver (--outputs lists them)
```
For scripts and other programs, [docs/control.md](docs/control.md) has every command and its
answers. **Settings → Library** can [back up and restore](docs/backup.md)
your profile. Use Ctrl+F in Settings to find a
control. Select a year or genre on an album, or open a track’s menu to
browse its credits. Alt+Left takes you back.

In **Visuals**, use the arrow keys to browse or 1 to 9 for the first nine views.
Press F or F11 to fill the screen and hide the controls. Escape returns to the previous
window size. Double-clicking the picture also switches between the two views.
Choose **Pop out** to put the picture in a separate window and return to browsing.
You can move and resize the window or use its arrow keys to change the picture.
Escape closes the floating window. Selecting Visuals brings the picture back into Arietta.

Oscilloscope (1) shows left above right on the same scale, with the last quarter of a second fading behind the lines.
Each side of the fixed Arietta outline (8) lights up with its channel, from
bass at the feet to treble at the top. Album (9) pairs the cover with both spectra:
the bright lines are the sound now, the fine ones inside them the moments before.
Spectrogram (6) shows the last eight seconds, left above right, with low notes at the bottom and
the strongest sounds in the brightest colours. In Vectorscope (X), mono draws a vertical line. A wider trace shows more
difference between channels. Equal signals of opposite polarity draw a horizontal line.

**You are asked once whether the pictures may flash.** "Lively" follows the music without holding back; "Calm" holds the
pictures back wherever they would flash too often. The button above the picture, or K, changes it. With some
music lively pictures flash many times a second, which can trigger seizures in people with photosensitive epilepsy.

In Spectral landscape (2 or L), the white line shows the sound now, with bass on the
left and treble on the right. Red ridges trace the last few seconds. Press 3 for
Spectrum bars.
These two, the spectrogram and Soundstage reach as high as the file does: to half its rate, 40 kHz at most. A clearer
line marks 20 kHz, about where hearing ends.
In Neon Boulevard (B), the windows on each side of a street follow their channel, and in the two towers behind them each note has a window of its own: a chord is a shape, and an octave higher it is the same one three floors up. It needs a graphics card. In Neon Harbour (N), the two channels light opposite banks of the waterfront.
The bass runs along the rails as light, the signs show how loud each side is, and treble brings the rain.

Soundstage (S) draws each frequency band as one line, bass at the bottom: its bright middle is where the band is heard from left to right,
its length how wide it is in stereo. Resonance (R) lights a string for each pair of bands.
Constellation (C) places notes on a spiral, one octave per turn, and connects
held notes that form consonant intervals. Vinyl (V) lights the grooves on each
side of a stationary record, with bass near the label and treble near the rim.

Keys in the window: Space plays and pauses, Ctrl+Left/Right previous and next, Shift+Left/Right
ten seconds back and on, Ctrl+Up/Down louder and quieter, Ctrl+Shift+Down silent and back,
[ and ] slower and faster (the pitch kept), = as recorded and back,
Ctrl+S shuffle, Ctrl+R repeat, Ctrl+1 to Ctrl+5 rate what plays (Ctrl+0 takes the rating away),
K in Visuals calm or lively pictures, Ctrl+F search, Ctrl+M the mini player in place of the window and back, Escape back. In a list of
tracks, Ctrl+click, Shift+click, Shift with the arrows and Ctrl+A choose several (Escape:
none). Everything can be reached with Tab; Settings lists the keys too.

Good to know:
- Your files are only read, unless you ask Arietta to write corrected names, ratings or the
  loudness it measured into them.
- Native DSD needs the DAC to itself: quit programs that keep a stream open on it. If DSD cannot
  go out natively, Arietta says why and converts it.
- Network players, Google Cast devices, AirPlay receivers and the phone remote use port 19870
  (TCP and UDP): let it in from your local network in your firewall (for example `sudo ufw allow
  from 192.168.1.0/24 to any port 19870`). Every such device keeps its own volume: turn it down
  first.
- An endpoint of Arietta's own waits at port 19871 (TCP) of its computer: let the local network
  in there. It lets in only the Ariettas paired with it by the six figures it shows. Arietta's
  volume works there as on a device of its own computer: turn it down before the first try.
- On Windows, an ASIO driver installed for your device is among the outputs (Settings, Output). It
  plays two channels, on the driver's first two outputs, and native DSD where the driver takes it.
  Choose the device's own driver: ASIO4ALL, FlexASIO and the like hand the sound on to Windows,
  and the signal path says so. Not fully tested yet.
- Something wrong with your sound device? Settings, Output, "report about the one in use" gives a
  report to put into your bug report. It names your system and your sound devices, never your
  music or your computer. **Live events** shows the last 200 playback changes across outputs
  since opening Arietta. Filter by a rate or event, then copy or save the matching lines.
  **Make it again** refreshes the full report including the unfiltered history.
  Below it are a silent check of the device and the bit-perfect
  self-test (`arietta-play --self-test` on the command line), which is heard: turn the volume
  down first.

## How Arietta is made

I'm a developer. I decide what Arietta does and how, AI agents write much of the code, and I test
it on my own gear. The backgrounds of some of the visuals were made with an image generator.
What you hear is not a matter of trust: the [measurements](docs/measurements) are published with the
program that makes them, and `arietta-play --self-test` checks on your own computer whether the
samples of a test signal come back unchanged.

## License

Arietta is free software under the GNU General Public License, version 3 or later (`LICENSE`).
Every file carries its licence in an SPDX header or in `REUSE.toml`; the texts are in
`LICENSES/`. The logo and the Arietta Sans typeface are the project's own (`branding/`):
the fonts under the SIL Open Font License 1.1, the logo and icons under CC BY-SA 4.0. The table
that folds letters for searching (`src/library/fold_table.inc`) is drawn from the Unicode
Character Database and carries Unicode's licence as well.

The ASIO output of the Windows programs is built with Steinberg's ASIO SDK, which Arietta uses
under the GNU General Public License, version 3 (`third_party/asiosdk/`). The Windows programs as
a whole are therefore under GPL-3.0-only; Arietta's own code stays GPL-3.0-or-later.

<img src="third_party/asiosdk/logo/asio-compatible-logo.png" alt="ASIO compatible" width="96">

ASIO is a registered trademark of Steinberg Media Technologies GmbH.

Audio CDs are read with libcdio (GPL-3.0-or-later), the music of game consoles is played with
Game Music Emu (LGPL-2.1-or-later), speed and pitch are changed with Rubber Band
(GPL-2.0-or-later), the connection to Google Cast devices is encrypted with OpenSSL
(Apache-2.0), each linked where it is found at build time. Album lookups use MusicBrainz data: names are CC0, genres are CC BY-NC-SA 3.0. Cover pictures
belong to their owners and are fetched for your own library.
Rips are checked against AccurateRip (accuraterip.com) and the CUETools database
(db.cuetools.net), and mended with the latter's parity; their checksums and the repair are
Arietta's own code, written from what those projects compute.

SACD, Super Audio CD, DSD and Direct Stream Digital are trademarks of Sony Corporation and/or
Koninklijke Philips N.V. Dolby, Dolby Atmos and DTS are trademarks of their owners, as are
Google Cast, Chromecast, AirPlay and other format and product names. Arietta is independent, not affiliated with or endorsed by any of
them, and uses the names only to say which formats it reads.

## Third-party code

| Directory | What | From | License |
|---|---|---|---|
| `third_party/sacd/` | SACD ISO and DSDIFF readers | The SACD decoder in Maxim Anisiutkin's MPD fork (commit in `UPSTREAM-COMMIT.txt`), built on SACD Ripper | `sacd_dsdiff.*`, `sacd_dsd.h`, `sacd_reader.h`: LGPL-2.1-or-later; `sacd_disc.*`: LGPL-2.1-or-later with GPL-2.0-or-later parts from SACD Ripper; `scarletbook.*`, `endianess.h`: GPL-2.0-or-later |
| `third_party/dstdec/` | DST frame decoder | FFmpeg `libavcodec/dstdec.c`, n9.1 (commit 74e4393595cf2b5857f0da925c4e0dd74ea306e5) | LGPL-2.1-or-later |
| `third_party/asiosdk/` | The interface of ASIO drivers (`asio.h`, `asiosys.h`, `iasiodrv.h`) and the ASIO Compatible logo | Steinberg's ASIO SDK 2.3.5 (`UPSTREAM.txt`) | The headers: GPL-3.0-only (the SDK's own choice of licence, `LICENSE.txt`); the logo: Steinberg's, used as its guidelines allow |

All can be combined with Arietta's GPL-3.0-or-later code. The ASIO SDK's GPL-3.0-only makes the
Windows programs GPL-3.0-only (above); its files are as Steinberg made them, unchanged.

Local changes in `third_party/sacd/` (each marked in the source with a comment starting
"Arietta:"):
- Removed the bundled DST decoder (`libdstdec`, which carried no licence) and its logging helper;
  `third_party/dstdec/` replaces them. `shim/` and `sacd_media.*` are ours and replace MPD's tag
  handler and input layer.
- `sacd_disc.cpp`: reads images with 65536 extra sectors in front, through a base offset. One
  fixed track layout (a track runs to the start of the next); upstream chose by an uninitialised
  flag. `get_duration()` follows it; `select_whole_area()` is new. Every member initialised; the
  text converter is closed after use (it leaked); parsing stays inside the area's TOC data; genre
  index checked; both track lists required, each area judged by its own table alone (a slot used
  again after a refused area kept that area's pointers into freed memory); no division by zero in
  `seek()`. Text conversion to UTF-8 rewritten (upstream's encoding names for Korean and Chinese
  were font names; ISO 646 was read as its Japanese variant); invalid text is read as ISO 8859-1,
  so the result is always valid UTF-8. `get_handle()` is public. `seek()` finds the frame that
  holds the time by the time codes in the sectors and passes over the frames before it (upstream
  went by the position in the track, which is up to a second off with DST); an area read as one
  stream keeps its length across a seek. Reading goes on behind sectors that cannot be read or are
  none of the area's (upstream stayed at the first and gave a silent frame for each sector to the
  track's end; garbage that passes for a sector it played): the frames are numbered by their time
  codes, a sector whose numbers neither follow nor are gone on from is passed over, and as many
  silent frames are given as numbers are missing, so what follows comes at its own time. A disc
  whose time codes say nothing is read as it comes.
  An image cut short before its second area's table keeps its first area (upstream closed the
  disc and said it was open).
- `scarletbook.h`: structures holding `std::string` or pointers moved out of the packed region,
  with defaults and a name; `area_data_size` is new.
- `sacd_dsdiff.cpp`: every member initialised; a file without usable properties before its audio
  is rejected instead of dividing by zero; plain DSD plays to its exact end, including a last part
  shorter than a frame; `close()` on a reader never opened no longer crashes. Every chunk must
  move the reading on (a size near 2^64 sent it back, for ever), a broken chunk behind the audio
  ends the reading of chunks instead of refusing the file, tags and audio are no larger than what
  is left of the file, and the room left in the audio is worked out without overflow. The
  checksum behind a DST frame (`DSTC`) is read and handed on (`get_frame_crc`, also new in
  `sacd_reader.h`) instead of being passed over. A seek goes to the nearest byte before
  the step down to a frame. A file cut short plays to the cut, with the length and the places of
  what is there. After what is no frame, the next frame's mark
  is looked for in pieces of 64 KiB (`find_frame_mark`) instead of a byte at a time with two
  system calls for each.

Local changes in `third_party/dstdec/` (also listed at the top of `dstdec.cpp`):
- Stand-alone C++ with its own bit and Rice code readers; no libavcodec types.
- Always outputs DSD; the conversion to PCM is removed.
- A failed frame becomes DSD silence and is reported; stricter input checks (no reads outside the
  frame, coefficients in range, an uncompressed frame must be complete).
- A probability table of length one has no entry in the stream (its value is 128). FFmpeg n9.1
  reads one there and misreads such frames. Only frames from our test encoder have shown this.

The port was checked byte for byte against the removed decoder and against FFmpeg's `dst`
decoder on a library of real DST material.
