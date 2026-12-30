<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Telling Arietta what to do from outside

There is one Arietta per listener. Started again while it runs, the program does not start a
second player: it hands what it was asked for to the one that runs, prints the answer, and
leaves. So the same commands work from a terminal, from a script, from a key the desktop's own
settings bind to a command, and from another program.

This page is the interface other programs can rely on. What it says stays as it is within a
version of the interface (`version` in every answer, now 1): things may be added (new commands,
new fields in an answer), but nothing named here changes its meaning or goes away without the
version going up.

## From the command line

```
arietta --play-pause | --play | --pause | --stop | --next | --previous
arietta --show                bring the window to the front
arietta --what                what plays
arietta --list-queue          the queue, numbered from 1
arietta --seek PLACE          +10 or -10 (seconds from where it is), or 83, 1:23, 1:02:03
arietta --volume V            up or down (3 dB, as the keys), mute (and back), or a level in dB: 0 (full), -12
arietta --rate MARKS          0 (no rating) to 5, of what plays (a track of the library)
arietta --speed S             faster, slower, as-recorded (and back), or 0.25 to 4: of music or of talk, as what plays is
arietta --shuffle HOW         off, tracks, albums
arietta --repeat HOW          off, queue, track
arietta --play-entry N        play the Nth entry of the queue
arietta --remove N            take the Nth entry out of the queue
arietta --move N,M            move the Nth entry to place M (3,1 makes the third the first)
arietta --clear-queue         empty the queue (the music stops)
arietta FILE...               play these now (files, folders, playlist files, cue sheets)
arietta --queue FILE...       ... at the end of the queue
arietta --queue-next FILE...  ... behind what is heard
arietta --together FILE...    one of several files opened at the same moment (a file manager
                              that starts a program once for each): taken as one, in name order
arietta --quit
```

`--play`, `--play-pause`, `--show` and files start Arietta if it does not run; every other
command then says "Arietta is not running." Places in the queue are counted as `--list-queue`
numbers them, from 1.

With `--json`, the answer of the Arietta that runs is printed as it came, on one line (see below),
instead of the words for a person; also when it refuses (and then the reason goes to the error
output too).

The program ends with 0 when what was asked was done, and 1 when Arietta does not run, refuses
(a place that is not in the queue, nothing playing to jump in), or the command line was not
understood.

Started with `--state FILE`, an Arietta keeps its queue in that file and is another player than
the usual one; commands given with the same `--state FILE` go to it.

## Over the socket

Each Arietta listens on a local socket that only its own user can reach:

- Linux and the BSDs: `$XDG_RUNTIME_DIR/arietta-HASH.socket` (the system's temporary folder
  where there is no `XDG_RUNTIME_DIR`), a Unix domain socket;
- Windows: the named pipe `\\.\pipe\arietta-HASH`.

`HASH` is the first 16 hexadecimal digits (small letters) of the SHA-1 of the full path of the
state file in UTF-8. The usual state file is `$XDG_STATE_HOME/arietta/session.json`, that is
`~/.local/state/arietta/session.json` where `XDG_STATE_HOME` is not set; on Windows
`C:/Users/NAME/AppData/Local/Arietta/session.json` (with forward slashes). Where the listener has
switched to a restored profile it is that profile's own, `profiles/ID/session.json` in the folder
of the library; the ID is `active` in the file `session.json.profile` beside the usual one. In a
shell, for the usual one:

```sh
state="${XDG_STATE_HOME:-$HOME/.local/state}/arietta/session.json"
socket="$XDG_RUNTIME_DIR/arietta-$(printf %s "$state" | sha1sum | cut -c1-16).socket"
printf '%s\n' '{"do":"what"}' | socat - UNIX-CONNECT:"$socket"
```

A connection carries one request and one answer. The request is a JSON object on one line,
ended by a line feed; the answer comes the same way, and Arietta then closes the connection.
A request is carried out once, when it has been read whole.

### Requests

Every request has `"do"`. The others:

| `do` | fields | what it does |
|---|---|---|
| `play`, `pause`, `play-pause`, `stop`, `next`, `previous` | | as the keys do; `play` goes on where the listener was |
| `show` | `token` (optional) | brings the window to the front; on Wayland, `token` is the activation token the desktop gave the program that asks (`XDG_ACTIVATION_TOKEN`), without which the window may not come forward |
| `quit` | | ends Arietta (the connection may close before an answer comes) |
| `open` | `paths` (array of full paths), `how` (0: play now, 1: at the queue's end, 2: behind what is heard), `together` (true: what comes within half a second of the last such request is taken as one, in the order of the names) | music from outside |
| `what` | | what plays (below) |
| `queue` | | the queue (below) |
| `play-entry`, `remove` | `entry` (its place, from 1) or `id` (from `queue`) | plays or takes out that entry |
| `move` | `entry` or `id`, and `to` (the place it is to have, from 1) | moves an entry |
| `clear` | | empties the queue; the music stops |
| `seek` | `to`: `"+10"`, `"-10"`, `"83"`, `"1:23"`, `"1:02:03"` | jumps in what plays |
| `volume` | `to`: `"up"`, `"down"`, `"mute"`, or a level in dB as text, `"0"` or lower | |
| `rate` | `marks`: 0 to 5 | rates what plays |
| `speed` | `to`: `"faster"`, `"slower"`, `"as-recorded"`, or a speed as text, `"0.25"` to `"4"` | |
| `shuffle` | `to`: `"off"`, `"tracks"`, `"albums"` | |
| `repeat` | `to`: `"off"`, `"queue"`, `"track"` | |

An entry's place changes as entries come and go before it; its `id` stays its own for as long
as it is in the queue. A program that looks at the queue and then acts on it should name the
entry by its `id`.

### Answers

Every answer has `"ok"` (true or false) and `"version"`; one that is not ok has `"error"`, a
sentence for a person. A request Arietta does not know is answered with `"ok": false`.

`what` adds:

| field | |
|---|---|
| `playing`, `paused` | booleans |
| `waiting` | true when nothing plays but there is a place in the queue where "play" goes on (stopped, or just started) |
| `title`, `artist`, `album` | text, empty where not known |
| `position`, `duration` | seconds (`duration` 0 for a station) |
| `index` | the place in the queue of what plays, or of where "play" goes on, from 0; -1 for none |
| `queue` | how many entries the queue has |
| `source` | the format of what plays, in words |
| `path` | the way to the device, in words: what is done to the samples and where they go |

`queue` adds `entries`, each with `id`, `title`, `artist`, `album`, `seconds`, and `index`, the
place of the entry heard (from 0; -1 for none). Note that `index` counts from 0 where `entry`
in a request counts from 1, as a person reads the list.

The words in `source`, `path` and `error` are for people: show them, but do not decide anything
from them, since they may be worded otherwise in another release.
