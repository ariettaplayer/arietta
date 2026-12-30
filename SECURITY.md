<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Security

## Reporting a problem

Please report anything that could let someone harm a computer that runs Arietta privately,
through the repository's **Security** tab ("Report a vulnerability"), not in a public issue.
Where that tab offers no such report, open an issue that says only that you have something to
report privately, and you will be given a way. Say what it is, how to bring it about, and which
version or commit you tried. You will get an answer, and a fix is released before the problem is
described in public.

Only the newest release, and the main branch, get fixes.

## What Arietta exposes

- **Files.** Arietta reads music, cue sheets, playlists, lyrics and pictures from your disks.
  Music is read for the library, measured, converted and written into in helper processes
  (`arietta-probe`), and the music of game consoles is played by its emulator in one, so a file
  that makes a decoder or the emulator crash or hang takes only the helper with it. On Linux
  that helper is confined before it reads anything: no network, no programs, and no file written
  but beside the files you asked to write into or in the folder you convert into. Files are
  written only when you ask: corrected names, ratings or measured loudness into your music
  (through a copy that is checked before it takes the file's place), a rip of a CD or music
  written as other files into the folder you choose.
- **Your own programs.** A second start of Arietta, and programs of yours, control the one that
  runs through a socket in your runtime folder that only you can open (`docs/control.md`).
- **The local network.** Port 19870 (TCP) is opened while music plays to a player on the network
  (UPnP or Google Cast: the player fetches the stream from it), and while the page for your phone
  is switched on (it is off by default). The phone needs six figures shown on the computer and
  then a key of its own; requests from outside the local network, or under another computer's
  name, are refused. While music plays to an AirPlay receiver, the receiver asks Arietta the time
  at port 19870 (UDP). When Arietta looks for players on the network it asks by SSDP and
  multicast DNS and listens for the answers; it then asks only the device that answered, at the
  address its answer came from. Arietta talks to a Google Cast device over TLS without checking
  its certificate (it is the device's own), as every program that plays to one does.
- **The internet.** Arietta goes online only for what you ask, and only there: looking an album
  up (MusicBrainz and the Cover Art Archive); the names of an audio CD put in a drive
  (MusicBrainz, by its table of contents); a CD being ripped (AccurateRip and the CUETools
  database, by its table of contents); a station of internet radio while it plays; a search of
  the station directory (radio-browser.info); the words of a song when you look them up
  (LRCLIB); a server of your own once you add it (Subsonic or Jellyfin: a token goes with each
  request, not your password, except to a server that takes no tokens, which Settings says);
  your ListenBrainz account and your Last.fm account if you connect them; the AutoEq project's
  list of headphones when you look for yours (GitHub); and whether a newer Arietta is out, once a
  day if you switch that on or when you press "Look now" (GitHub). Tokens are kept in a file only
  you can read.
- **An endpoint.** `arietta-endpoint`, a program of its own for a computer beside a DAC, waits at
  TCP port 19871 for Ariettas on the local network, as long as you let it run. It plays for those
  that were paired with it by the six figures it shows; its audio is not encrypted.

What anybody on the network or a file can send is fuzzed (`tools/fuzz.sh`, see
`fuzz/README.md`), and every fault found becomes a test.
