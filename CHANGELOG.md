<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Changes

## 0.4.0 (2026-12-15)

- **"Everything as DSD" is quieter** (not fully tested yet): at DSD64 and DSD128 a modulator that
  looks ahead before it decides each bit leaves some 25 dB less noise in the audio band, where the
  computer keeps up with it (the signal path says which modulator is at work). DSD512 too.
- **Upsampling to the rate you choose** (twice, four times, up to 192 kHz, or 192 kHz for
  everything), and **two more filters** (not fully tested yet): one with little ringing before a
  sound, and an apodizing one. The resampler's filters now reach 180 dB. Graphs beside SoX's are in
  `docs/measurements`.
- **ASIO® on Windows** (not fully tested yet): an ASIO driver of your device is among the outputs,
  with native DSD where the driver takes it. Turn the volume down before the first try.

  <img src="https://raw.githubusercontent.com/ariettaplayer/arietta/main/third_party/asiosdk/logo/asio-compatible-logo.png" alt="ASIO compatible" width="96">

  ASIO is a registered trademark of Steinberg Media Technologies GmbH. The Windows programs are
  built with Steinberg's ASIO SDK under GPL version 3, which makes them GPL-3.0-only.
- **An endpoint of Arietta's own** (`arietta-endpoint`, not fully tested yet): a small program for
  a computer beside a DAC that plays what Arietta on another computer sends it, bit-perfect over
  the network, with the signal path checked at the far end. Paired once by six figures it shows;
  its computer must let the local network in at port 19871. Turn the volume down before the first
  try.
- **A new look**: light or dark as your system is (Settings › General › Colours), signs in the
  bar, a home page with what you were listening to, the queue with pictures and entries you drag
  where they are to play, a larger album page, and an About part in Settings. A step of the
  signal path on "Now playing" leads to its setting.
- **A word when a newer Arietta is out**, if you switch it on (Settings › General).
- **Loud masters are no longer cut off where Arietta changes the rate**: a track whose peak is
  known is lowered just enough, and the signal path says so.
- **The reader of your files is confined on Linux**: no network, no programs, no writing anywhere
  but where it writes for you. The programs are built hardened.
- **Karaoke and "voice quieter" are taken out for now**: the voice quieter took too much of the
  music with it. Synced lyrics stay.
- **Loudness measured by an earlier version is measured again, once, in the background**, while
  "everything equally loud" is on: its peaks read low. For a large library this takes hours.

Fixes:

- **Your data**: a library folder that cannot be read no longer loses its music; ratings and
  plays given during a scan are no longer lost; a rip never replaces files that are there; an
  imported equaliser profile never replaces one you kept; settings that cannot be read are set
  aside, not written over; taking a folder out of the library asks first; writing as other files
  never writes over the library's own files or a playlist of yours. Before a library is brought
  to a newer version, a copy of it is kept.
- **Playback**: a device that fails or is unplugged no longer stops playback for good ("play"
  goes on where you were); a track chosen to play next while another ends is the one heard; a
  float file with samples that are no numbers no longer clicks; 32-bit music through PipeWire is
  left alone at full volume; a song to a receiver over HDMI begins whole; files at unusual rates
  (22254 Hz) play; DSF files over 2 GiB play to their end on Windows.
- **Loudness and the equaliser**: the true peak is measured where it is; loudness tags that
  cannot be right are not believed; an equaliser profile's "BW Oct" widths are read as written.
- **CDs**: a CD MusicBrainz does not know no longer gets another album's names (you choose, or
  type them by hand); a damaged disc can be read once instead of twice, with the time left shown;
  rips say more truthfully when a track is not right.
- **Security and privacy**: a damaged SACD image or DSDIFF file can no longer crash Arietta or
  take gigabytes; a device on the network can no longer have Arietta send requests elsewhere; a
  server typed without `https://` is asked by HTTPS first, and its token is never shown in an
  error; the report about an output leaves out serial numbers and addresses; the queue's file is
  yours alone.
- **Windows**: the endpoint and `arietta-library` write to PowerShell in UTF-8; `--outputs` puts
  ids in quotes, ready to copy; a library folder on a cloud drive no longer stops the watching.
- And many smaller fixes.

## 0.3.0 (2026-12-11)

- **Arietta for Windows** (10 from version 1903, and 11; 64-bit): an installer for you alone,
  no administrator needed, that puts Arietta into the Start menu and into "Open with" for every
  kind of file it plays, with "Play with Arietta" and "Add to Arietta's queue" on those files
  and on folders; several files opened together are played together, in the order of their
  names. It plays through Windows' shared sound (following Windows' default device when that
  changes) or straight to a device in exclusive mode, DSD over PCM included; the keyboard's media
  keys work while another window is in front, and Windows shows what plays where it shows media.
  Audio CDs are played and ripped as on Linux. The library, the queue and the settings are kept
  in `%LOCALAPPDATA%\Arietta`. New, and not fully tested yet. Not signed yet: Windows says it
  does not know the installer.
- The word in the bar for a speed or pitch that is switched off says so ("pitch −1 off").
- **Through PipeWire, a sound card turned down below full volume could still be shown as
  bit-perfect.** It is shown as changed now, and the path line names the volume.
- An output that will not take a track (a device busy or gone, a receiver that says no) stops the
  playing there, with its reason once; "play" tries the same track again, instead of going
  through the whole queue.
- Many tracks chosen at once in every list of tracks and in the queue: Ctrl+click and
  Shift+click, Shift with the arrows, Ctrl+A for all, Escape for none. A bar under the list says
  how many and offers what can be done with all of them: play, play next, add to the queue or a
  playlist, rate, show in the file manager, open in a program of your own, write as other files,
  take out of a playlist or the queue. The columns of the tracks table are yours to choose
  (right click or the menu key on a heading), sample rate, bits and last played among them.
- Google Cast and AirPlay: a Chromecast, a loudspeaker, receiver or television with Google Cast
  or AirPlay is an output like a network player, found on the network or added by its address.
  Arietta plays and sends it the sound: to Google Cast as WAV up to 96 kHz and 24 bits, to
  AirPlay as Apple Lossless at 44.1 kHz and 16 bits (more is resampled and dithered; DSD as
  PCM). Their own volume is never touched. `arietta-play --cast` and `--airplay`. AirPlay uses
  port 19870 in UDP as well, so the one firewall rule for network players covers it. An AirPlay
  receiver plays what it is sent half a second later, or 0.25, 1 or 2 s as chosen for it
  (Settings, Output; `--airplay-delay`): that is also how long a jump or a resume takes to be
  heard there. Google Cast is not fully tested yet.
- A mini player: a small window with the cover, what plays, its keys, the place in it and the
  mark, in the place of the full window (Ctrl+M, "mini" in the bar, or the icon's menu). Ctrl+M
  again or closing it brings the full window back, and Arietta starts in whichever was shown
  last. It can be kept above other windows where the system lets a program ask for that (not on
  Wayland, where the desktop's own menu of the window has it).
- **A bit-perfect self-test** of the output in use (in the app under the report about the
  output, or `arietta-play --self-test`): a quiet pattern of noise is played through the output
  with the settings music plays with, recorded back from the sound system's monitor of it (or an
  input cabled to the output, or a card's own loopback, when it is played to directly), and
  compared sample by sample: bit-perfect, or what became of it (a volume, dither, bits cut,
  resampling, samples lost or repeated, channels moved, polarity), with numbers. It is heard:
  turn the volume down first.
- **Karaoke**: the song's words over the whole window (Ctrl+K, or "Karaoke" beside the lyrics on
  "Now playing"), the line being sung large with each word lit as it is sung, the next line
  below it; F11 for the whole screen. Times of single words are read from `.lrc` files in their
  "enhanced" form (a time before each word) and from ID3's synchronised lyrics by syllables;
  where a file has times of lines only, the words are spread over each line by their letters.
- **The voice made quieter**, for singing along (on the karaoke page, or Settings, Sound; off
  unless asked for): frequency by frequency, what is the same in both channels taken out between
  150 Hz and 8 kHz. The bass, the cymbals and whatever is placed to one side stay as they were;
  anything else in the middle goes with the voice, and a voice with much echo stays in part. Only
  for music in two channels.
  `arietta-play --voice-quieter`.

## 0.2.0 (2026-12-09)

**CDs ripped.** From the CD page or `arietta-library rip`: read once where AccurateRip or the
CUETools database prove a track, otherwise twice and again sector by sector until the readings
agree; the drive's offset found from the disc where AccurateRip knows it, its cache measured and
emptied, its error pointers and sub-channel used where it gives them; damage the reading could
not get past put right with the CUETools database's parity, and said so. FLAC by default (or any
kind the converter writes), a file per track or the disc in one, with a cue sheet and a log.

**Music on a server of your own**: Jellyfin, or one that speaks the Subsonic API (Navidrome,
Gonic, Airsonic, Ampache). Its albums, artists and a search on a page of their own, the files
played as they are on the server (DSF as DSD where the output takes it), plays counted there.
Tried against Navidrome and Jellyfin. A server is called what it is and where ("Navidrome on this
computer") unless you give it a name of your own. A file on a web server can be jumped in now.

**Sound**
- Speed and pitch, each without the other (with Rubber Band), for audiobooks, talks and
  practice; audiobooks and podcasts have a speed of their own.
- Crossfade between tracks that follow each other by themselves (between the tracks of one album
  only when asked); never where you jump.
- Noise-shaped dither where a stage brings the sound to 16 bits or fewer at 44.1 or 48 kHz.
- A setting that does nothing to what plays (the DSD filter while a FLAC plays, say) is taken on
  without a break in the sound, and the Sound settings say what they do to what plays now where it
  is not plain (a station has its own level and speed and no end to fade from).
- A recording whose sound changes part way (another rate or number of channels) plays on in the
  new kind instead of ending there.
- The music of game consoles and home computers, played by emulating their sound chips (with
  Game Music Emu): NSF and NSFe (NES), SPC and SP2 (Super Nintendo), GBS (Game Boy), VGM and VGZ
  (Master System, Mega Drive and others), GYM, HES, KSS, AY and SAP. A game's songs in one file
  are a track each, with their names; a song plays for as long as the file says, else twice
  through its loop, then fades.

**Library**
- Albums and playlists written as files of another kind (FLAC, ALAC, WAV, Opus, AAC, MP3) into a
  folder you choose, with their names, pictures and loudness; written again, only what changed is
  made anew, and the folder can be kept in step (for a player's card or a phone). The files of
  the library are never touched.
- Classical music by work: the composers of classical music beside the album artists (every
  composer on asking), a composer's works with their recordings, each played as a whole in the
  order of its movements. Writers named together with commas ("Laurence Tolhurst, Robert Smith")
  are taken apart, those written surname first ("Bach, Johann Sebastian") are not.
- A long track (twenty minutes or more, five for an audiobook or a podcast) goes on where you
  left it when you start it again yourself.
- Files that name their own parts are a track per part: FLAC's own cue sheet, the chapters of
  long MP4, M4B, Matroska, Ogg and MP3 files.
- Playlist files in the music folders appear among the playlists by themselves, as their files
  say (an album's own list beside it is passed over); a copy of your own can be changed. PLS
  (with files, not only stations) and XSPF are read and written.
- Rules about other playlists (`in Favourites`, `not in ...`) and about the files' own fields
  (`tag mood is calm`).
- The loudness that was measured goes into the files when you ask (ReplayGain's tags, R128 in
  Opus files), for other players to use; not into DSD. Ratings go into MP4 (M4A, AAC, ALAC) and
  WMA files too, and names written into an M4A file no longer leave a second copy of its iTunes
  atoms in capital letters.
- The search finds Chinese, Japanese and Thai names by any part of them, since those scripts put
  no spaces between words.
- Library folders on a network share (NFS, SMB, sshfs and the like) are looked through again
  every quarter of an hour, since what another computer changes there is not seen otherwise.
- The words of a song looked up in LRCLIB when you ask; all lines a little sooner or later where
  a file's times are off.

**The app**
- The window opens as it was left: its size, its place (except on Wayland, where the desktop
  places windows) and whether it was maximized; a first start fits the screen.
- The keys other players use: Ctrl+S and Ctrl+R for shuffle and repeat, Ctrl+Shift+Down to
  silence, Ctrl+1 to Ctrl+5 to rate what plays (Ctrl+0 to take it away), Ctrl+Q to quit; all
  keys listed under Settings. Text fields have the usual menu to cut, copy and paste.
- A track's file or an album's folder shown in the file manager, and programs of your own (a tag
  editor, a spectrum viewer) in the menus of tracks and albums.
- More of the running app from the command line: the queue, seek, volume, a rating, speed,
  shuffle and repeat; the interface for other programs written down (`docs/control.md`).
- The phone's page: playlists, the rating of what plays, the song's words following the music,
  an icon for the phone's home screen, and a code its camera reads to open the page and be let in.
- Adding a server or a network player that is there already says so.

**Building.** New optional libraries: Game Music Emu (game music) and Rubber Band 3 (speed and
pitch); without them Arietta builds as before, without those two.

## 0.1.0 (2026-12-07)

The first release. Arietta is a music player for Linux that plays DSD as DSD and PCM as it is,
straight to PipeWire or to the device itself, and says what happens to the samples on the way.
Everything below is new.

**Sound**
- Native DSD from DSF, DSDIFF (plain and DST-compressed) and SACD images (stereo and
  multichannel areas), through PipeWire or directly through ALSA; DSD over PCM (DoP) for DACs
  you say understand it; Arietta's own conversion to PCM, with a choice of three filters, where
  the device takes no DSD. DSD is never converted without saying so.
- Bit-perfect PCM in the file's own rate and format. Where the device forces a change, Arietta's
  own resampler, dither and channel mapping do it, and the signal path names each one.
- The signal path under the seek bar says "bit-perfect" only when it has checked that nothing
  touches the samples, and otherwise names what does: a volume, a resampler, another program,
  the sound system's mixer.
- Dolby Digital, Dolby Digital Plus (with Atmos), TrueHD, DTS and DTS-HD handed to an HDMI
  receiver as the file has them, kept running through pauses and jumps; DTS CDs ripped to FLAC
  or WAV recognised instead of played as hiss.
- CDs mastered with pre-emphasis played with it undone, where the disc or its cue sheet says so.
- To players on the network (UPnP/DLNA receivers and streamers), as DSD where they take it.
- No clicks at pause, seek or skip; a volume that does nothing at full volume.
- Systems without PipeWire play through ALSA's default device (PulseAudio, ALSA's mixer), and
  the path says what it cannot see there.

**Optional processing** (experimental, off by default, named in the signal path when on). Equal loudness by
track or album (EBU R 128), a parametric equaliser that reads AutoEq and Equalizer APO profiles,
crossfeed, room-correction filters, upsampling with four filters, PCM made into DSD, and surround
mixed down at levels of your choice.

**Formats.** DSF, DSDIFF, SACD ISO, and everything FFmpeg decodes (FLAC, ALAC, WAV, AIFF,
WavPack, APE, MP3, AAC, Ogg Vorbis, Opus, tracker modules and more); cue sheets beside a file or
inside it, M3U playlists in any old code page, the sound of video files. Audio CDs in a drive,
read ahead of what plays and named from the disc and MusicBrainz. Internet radio by address, from
`.pls` and `.m3u` files, or found in the radio-browser.info directory.

**Library.** Watches your folders, follows moved and retagged files, and never marks music
missing because a drive is unplugged. Albums as tiles or a list, every track as a table narrowed
and sorted by anything; playlists and smart playlists written as rules; ratings; listening
statistics; lyrics from files and tags; corrected names kept in the library and written into the
files only when you ask, through a checked copy; ratings, play counts and playlists taken in from
Strawberry, Clementine, Rhythmbox, Kodi, MPD, iTunes or MusicBee; ratings read from the files and,
when you ask, written into them. Album lookup on MusicBrainz with covers from the
Cover Art Archive; what you listen to sent to your own ListenBrainz account if you connect it.

**Desktop.** A Qt app with media keys and the desktop's media widget (MPRIS), one instance that
takes files from the file manager and the command line, notifications, a tray icon, and a page
for your phone's browser on your local network. `arietta-play` and `arietta-library` do the same
from the command line, and `arietta-play --report` and `--device-check` tell what a sound device
really does, for bug reports.

**For everybody.** The whole window works with the keyboard alone and tells screen readers what
everything is; the window in English or German (the system's language by default, numbers and
dates in its way); a larger text size and more contrast under Settings.

**Requirements.** Linux with GCC 14 or later, CMake, FFmpeg 5.1+, TagLib 2+, SQLite 3.35+, and
for the app Qt 6.8+. PipeWire and ALSA for sound. Built and tested on Arch, Debian 13, Ubuntu
26.04 and Fedora 44; built for 64-bit ARM and tested there under emulation only.

**Not in this release, or not finished**
- Windows: Arietta builds and plays there (WASAPI, shared and exclusive), but there is no
  installer, no media keys and no notifications on Windows yet. macOS is not supported.
- A network player's own delay is not known to Arietta, so what is shown can be a little ahead
  of what that player plays; tracks without a gap to such players are untried.
- DSD over PCM is tested in stereo only. A receiver over HDMI must be switched on before music
  is played to it.
- No ripping of CDs, no Last.fm, no editing of pictures in tags.
- In German too, the words of the sound engine (the signal path, its notices about the sound),
  the command-line programs and the phone's page are English.
