<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Back up and restore

## From the window

In **Settings → Library → Backup and restore**, choose **Back up…** and
select a parent folder. Arietta saves the session, waits for the queue
and creates a timestamped backup. Leave the app open and avoid editing
the library during the copy. Nothing else needs to be installed, on
Linux or on Windows. The current backup format supports library schemas
18 through 21.

Choose **Restore from backup…** and select the timestamped folder. Check
the counts and watched folders in the preview. Cancelling there writes
nothing. **Restore a copy** creates a separate profile beside the original
database under `profiles/`. **Switch and restart** selects it for future
desktop starts. This stops playback. To undo the switch, choose
**Previous profile…** in the same section and restart. Neither profile is
deleted. Cancelling after the copy is ready leaves it on disk.

If the drive letter or mount point changed, use **Find it elsewhere**
after the first scan. Check the output and volume before playing.
If the desktop cannot start, close Arietta and move the small
`session.json.profile` file beside the original session file to a safe
place. The next launch uses the original profile. With a custom state
filename, the selection file uses that name plus `.profile`.

## From the command line

Close Arietta first so the queue, settings and database agree. The
`arietta-library` program that comes with Arietta does the same as the
window; nothing else needs to be installed. It reads Arietta library
schemas 18 through 21. Choose a new folder on a drive with space for the copy.
Its parent folder must already exist.

```bash
arietta-library backup create "$HOME/Arietta backup"
arietta-library backup inspect "$HOME/Arietta backup"
```

With no path arguments, `create` follows the desktop profile selection.
For a custom profile, add both `--library PATH` and `--state PATH` to
`create` using the same paths as when starting Arietta. A library used
only from the command line can have no session. In that case the tool
creates a minimal one. Keep your music files backed up separately.

**Inspect** checks the file hashes and database and prints the watched
folders and counts of tracks, playlists, listens, edits, queued items and
saved assets. It leaves the backup and your profile alone. Keep the whole
folder together, including `backup.json`. Checksums detect accidental
changes. Only restore backups you trust.

## Try a restored copy

```bash
arietta-library backup restore "$HOME/Arietta backup" "$HOME/Arietta restored"
arietta --library "$HOME/Arietta restored/library.db" --state "$HOME/Arietta restored/session.json"
```

Restore checks the backup, prepares a separate profile and publishes it
only after verification. An existing destination is refused. Your usual
profile remains the default. Use the same two arguments whenever you want
to open the restored profile. If the music moved, open **Settings → Library**
and choose **Find it elsewhere** beside each unreachable folder after a scan.
Check the preview before confirming. Recheck your output and volume before
playing anything.

## What travels with you

- The library database includes your edits, notes, ratings, listens, playlists
  and stations. Saved pictures, lyrics, equaliser profiles and correction
  files travel with it. Restore updates the paths of downloaded pictures.
- The queue, position and portable preferences such as language, theme,
  text size, row spacing, how the albums and tracks are shown, lyric timing
  and playback speed come from the session files. Window positions, the
  converter's and ripper's folders and your own programs in the menus stay
  with this computer.
- Listening presets travel too (Settings → Sound → Presets): choose one on
  the new output to take its processing settings in one step.
- Choose your audio output and processing settings again. Output routing,
  DoP and hardware volume permissions, paired phones, endpoint keys,
  server logins, Last.fm and ListenBrainz credentials are left out.
  Unsent listens remain in the original profile. Restoring a backup clears
  the copy’s outgoing queue so a new account cannot receive old listens.
- Treat the backup as private. It contains listening history, paths and
  saved URLs, including any access information you put directly in a URL.
  Files are stored without encryption. Linked asset files and folders
  cause the copy to stop so it cannot silently follow them elsewhere.
