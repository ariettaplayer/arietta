<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Changes

## 1.0.0 (2026-12-30)

If you play to Arietta on another computer (`arietta-endpoint`), update both: 1.0.0 and older versions do not play together.

If you come from 0.6.3 or older: the first start brings your library up to date, and older versions cannot open it
afterwards. The library as it was stays beside it.

**New**

- **A new look**: what plays takes the page, with a large cover, what comes next, and the way of its sound beside it. Albums have
  pages in the colour of their cover, and Home, Artists and Settings are calmer and easier to read.
- **The visuals are drawn anew**, most of them by the graphics card: Neon Boulevard, whose two towers light a window for each note,
  Neon Harbour, Soundstage as fine lines, the oscilloscope, bars, levels and VU meters of glass, Constellation with the names of
  chords, Resonance, Album and Spectral landscape. Scales of frequencies say where they end, and Levels shows LUFS.
- **Calm or Lively**: the visuals begin calm. Lively ones can flash many times a second, which can trigger seizures in people with
  photosensitive epilepsy, so Arietta asks first.
- **"Play straight to it"**: where your system keeps your DAC from getting exactly what is in the file, one button under
  "Now playing" plays to it directly. If that makes it louder, the music waits until you press play.
- **Players on the network** (televisions, receivers and other UPnP players) get each song by itself, with its title, cover and
  length on their screen. One that does not play what it is sent is sent simpler forms by itself, and what it is sent at the most
  is a choice under Settings, Output.
- **The computer stays awake** while music plays. The screen still turns off as you have set it. You can switch this off in Settings,
  General.
- **Folders**: files are in the order of their numbers ("2" before "10"), words narrow a folder, and a folder can go into a playlist.
- **First start**: "Choose a folder" asks for the folder at once.
- **German and Croatian**: the player's messages, the way of the sound and the reasons when something does not play are in your
  language too.

**Better**

- **Ripping**: more careful with drives that repeat audio from their memory. A track is only called accurate as far as something proves
  it, what one database proved is never changed for another's word, and short silences a drive puts in place of damaged music are found.
- **AirPlay** begins right after another output was used on the same receiver.
- **Playing**: DSD keeps its own level beside levelled tracks, 384 and 768 kHz files play without gaps on devices of lower rates, and
  mono files go through a room correction made for two loudspeakers.
- **An output that fails in the middle of a song** no longer counts it as played to its end, and "play" goes on from there.
- **Signal path**: noise, dither and filters switched on in PipeWire itself are named, and so are sound cards that encode to Dolby
  Digital or DTS.
- **Your library**: ratings and notes stay while a file cannot be opened, and what you put right for one recording is never written
  into another.
- **Equaliser files** with thousands separators ("1,000 Hz") are read as they are meant. Files with other filters for each side are
  refused, with the reason.
- **Files**: jumps in FLAC and Speex inside Ogg land where they should, and SACD images and DSDIFF files cut short play to the cut.
  A cue sheet you open counts more than the one beside the file.
- **Windows**: Arietta's level in the volume mixer is kept, links to folders no longer bring the same music twice, and a balance to one
  side is named.
- "Play next" of thousands of tracks is instant in a very long queue, and the list of outputs no longer jumps when players on the
  network answer.
- After a start or a stop, "next", "previous" and the place in the track go by the track that is shown.
- **By the keyboard and with a screen reader**: the words of a song can be read to their end, long lists of outputs follow the keys, and
  Levels says its readings.
- `arietta-library` and `arietta-play` use the restored profile the window shows.
- Many smaller faults.

## 0.6.5 (2026-12-25)

If you come from 0.6.3 or older: the first start brings your library up to date, and older versions cannot open it
afterwards. The library as it was stays beside it.

- **Words are shown whole** in German and Croatian and in small windows, where buttons, headings and explanations were cut
  off or ran out of the window. With an audio CD in the drive and a music server added, "Settings" no longer slides under
  the player's bar.
- **Several tracks chosen in a small window**: what is done less often is under "More…", so the list keeps its room.
- **Speex files** play in the Flatpak and on Windows too.
- **Debian and Ubuntu packages**: Arietta could end when two parts of it looked at an audio CD at the same moment.
- Settings, About has a link to Arietta's privacy policy.
- The Windows folder and installer carry the licence texts of every library in them; six were missing.

## 0.6.4 (2026-12-24)

Most of this release mends faults found by going through all of Arietta's code. Update before you write tags into WAV, Ogg,
Opus or WavPack files, or move albums while Arietta is running.

**There is no way back to 0.6.3 with the same library**: the first start of 0.6.4 brings it up to date, and older versions
cannot open it afterwards. The library as it was stays beside it, as `library.db.before-v20`.

**Your library**

- **Ratings, plays, notes and corrections are kept** when you move music to another disk while Arietta looks through your
  folders, when the cue sheet of an album in one file is away for a while, and when a disk mounted inside a music folder
  stays away for longer than 30 days.
- **A scan that was cut off** no longer leaves albums out of the Albums page, and what could not be read because a disk or
  share went away is read once it is back. The first scan puts right what an earlier version left out.
- **Files without tags that you rename** are called by their new names, and search finds them by those.
- **Playlist files**: a faulty one in a music folder no longer keeps the library from being updated, and lists saved by VLC
  find files with spaces and accents in their names.
- **Sets of discs** in folders like "CD1" and "CD2" play disc by disc where the tags name no disc.
- **"At random"** gives a new order every day and at every "Again".
- Names corrected only in capitals or accents are shown corrected in the lists.
- `arietta-library remove` says what would be lost with a folder, and then needs `--yes`.

**Your files**

- **Writing names, ratings or loudness into a file never costs it another text**, such as one in old Windows letters. Where
  one would be lost, the file is left as it is and the reason is said. Half stars are kept wherever the file can hold them.
- **Albums written as other files** play on without a tick between their tracks, also from DSD and from hi-res to 44.1 or
  48 kHz ("Are made again" makes older ones anew). Two editions with the same names both go onto a card.
- **A full disk or a file that cannot be read to its end** never leaves a broken copy called done, and the only recording left
  in your library is never written over or removed.
- **Damaged FLAC, WavPack and TTA files**: a damaged spot is silence of the same length, and Arietta says so. It could
  play as noise without a word, or make the rest of the track come early.
- **SACD images**: a bad spot costs the moment that lies there, not the rest of the track.

**CD ripping**

- The repair changes a track only where its answer is checked. On a disc of another pressing it could put clicks into tracks
  that had been read rightly.
- A drive's read offset is no longer settled by one disc of another pressing. One found that way before is looked for again.
- Discs that begin with a data track are ripped without reading all of it first.
- A CD changed for another during a pause is noticed, and what was read ahead is kept from one track to the next.

**Sound and outputs**

- **"Bit-perfect" is said more strictly.** Not on PipeWire where the sound system applies the volume itself ("Pro Audio"
  profile) or a DAC follows another device's clock, nor on Windows through the shared engine. Windows' exclusive mode and
  ASIO® can still be. ASIO is a registered trademark of Steinberg Media Technologies GmbH.
- **DSD over PCM on the system's default output** now holds for one device, so it never reaches another by accident. If you
  had it on, switch it on again while your DAC plays (Settings, Output).
- **Loud MP3, AAC, Opus and other lossy files** are played just low enough not to clip where their loudness is known.
- **Pause, next, stop and the volume** answer at once near the end of a track with a crossfade on, and hold for a Dolby or
  DTS track that is about to begin. "Stop after this track" holds before a track of another format too.
- **"Play next"**, moving and shuffling work as expected while nothing plays and while an output is being opened.
- **Another output can be chosen at once**, and Arietta quits at once, while the present output does not answer.
- An equaliser profile with an impossible number plays without that line; it could send noise at full level.
- Direct output on Linux: cards that take some formats only at certain rates play every file they can as it is.
- **Linux where PipeWire is not running**: Arietta no longer now and then hangs when it is closed. PipeWire before 1.6.12,
  such as Ubuntu 26.04's, could make it wait for ever.

**To the rest of the house** (not fully tested yet)

- **An endpoint of Arietta's own** comes back as loud as the slider says after its connection was lost, not at full volume.
- **Network players and Chromecast show each track** with its title, artist, cover and time, and go on to the next one without a gap
  where they can. Settings, Output, "Network player: tracks" changes how.
- **More network players play what they are sent**: it says how long it is and is named as the player names it, as any file is. A
  player that does not play it is sent other forms by itself, one after the other, until it plays or Arietta says what it tried.
- **The pause and play keys of a network player's own remote** hold for Arietta too: paused there, it shows a pause, and the music
  goes on from the same place, whether you press play there or here. Some receivers began the song again while the time
  here ran on.
- **A network player, Cast device or AirPlay receiver** that another app takes over is left to it, and "play" goes on from the
  same place. One that does not answer no longer holds Arietta up.
- **Servers of your own**: your name and password go to a server without encryption only if you type `http://` in front of its
  address yourself, and never to one whose certificate is not trusted.
- **ListenBrainz and Last.fm**: connecting again keeps what waited to be sent, and the track you quit on counts too.

**The window**

- **A double click on an album plays it**, on the Home page too.
- **The button that opens a list closes it again** (the outputs beside the volume, "More…", every list of choices). The outputs
  are called there what Settings calls them, with the way to them behind.
- **Edit tags** asks before names you typed are dropped.
- **Guests, composers and conductors** found by the search open a page with their tracks. It was empty.
- **Large libraries**: choosing tracks no longer holds the window for seconds.
- **What cannot be undone** needs a second press that is meant; a double click no longer counts as one.
- The CD page and the report about an output scroll, so everything on them can be reached.
- Ratings and notes given on the pages "Tracks by", "Genre" and "Year" are shown there at once.
- On discs with a stereo and a multichannel version, "Next" and "Queue" take the one you chose.
- **Windows**: a file name cut in the middle of an emoji no longer ends Arietta at every start, and tags can be written into
  files on a NAS that lets you write.
- **Debian and Ubuntu**: nothing updates an Arietta installed from a `.deb` file, so its first start now asks, as on Windows,
  whether it may look for a newer one once a day. It only tells you, and downloads nothing.

## 0.6.3 (2026-12-24)

- **Scratched CDs rip quickly again.** 0.6.2 could take several times as long over a scratched disc as it should: 40
  minutes instead of 12 over one. What it ripped was right. A drive it had slowed down is put right by itself at the next rip.
- **The time left** while a CD is ripped no longer says hours because the first track is damaged.

## 0.6.2 (2026-12-23)

- **CD ripping, reworked.** Before its first rip Arietta tries your drive for the way of reading that
  suits it, and changes it if the drive slows down or stalls. Drives that took hours over a disc can
  take minutes. A reading counts only if it is sure to come from the disc; what stays unsure is named in the
  log. Until now, some drives could leave a fifth of a second of silence at the start of a track: rips whose log
  says "doubtful" or "mended" are worth making again. Not fully tested yet.
- **Hidden music before track 1** that a drive cannot read is no longer left out without a word.
- **The first scan of your music is much faster**: about three times as fast from an SSD, more than
  twice as fast from a hard disk.
- **A quicker window.** It opens in half the time with a large library, and search answers sooner. Where many artists
  match, they keep to two lines, so the albums and songs stay in view ("More artists" shows the rest).
- **Moved and renamed files** are recognised by their music, so another recording no longer inherits a song's
  rating and title.
- **Less memory** in use after a scan.
- **HDMI receivers**: going from one kind of file to another (FLAC, then AAC) no longer brings a second of
  silence where the receiver's signal stays the same.
- **Exclusive mode on Windows**: a device that refuses one form of a format, or needs a moment between two
  songs, is tried again in the other forms. Not fully tested yet.
- **`arietta-library drive-test`** shows why a CD drive rips slowly or wrongly: it reads a few seconds of a disc
  in twelve ways and says where the drive stalls.

## 0.6.1 (2026-12-22)

- **Ripping to Opus works.** Until now every rip of a CD to Opus stopped after its first track
  ("the encoder libopus would not start"). Rips to the other kinds of file were not affected.
- **A rip tries its files first.** If they cannot be written (a folder that takes no files, for
  one), Arietta says so before it reads the disc.
- **Croatian** corrected: the playback speed, which said "faster" of slower playback too, and the
  wording in several places.

## 0.6.0 (2026-12-22)

- **Visuals.** Pictures of the music as you hear it: the stereo picture (Vectorscope and
  Soundstage), spectrum and bars, VU and level meters, Spectral landscape, Constellation (the
  notes being played), Vinyl, Neon Harbour and more. Arrow keys or a letter change the picture,
  F shows it on the whole screen, and Pop out keeps it in a window of its own while you browse.
  Nothing is worked out while no picture is shown.
- **Your own notes on albums and tracks.** Write where you got an album, what to listen for, a
  favourite moment. Notes stay in Arietta's library; the files are left as they are. They show
  on the album's page, beside the track and under Now Playing.
- **A word before a playlist gets something twice.** Adding tracks or an album that are already
  in a playlist asks whether to add only the others or all of them again.
- **Last.fm.** What you listen to can be scrobbled to your Last.fm account (Settings › General ›
  Last.fm): connect, allow Arietta on Last.fm's page, and tracks are scrobbled by Last.fm's own
  rule, with "now playing" and everything heard offline sent later. Not fully tested yet.
- **Croatian.** The window speaks Croatian (Settings › General › Language), and so does the
  Windows installer.
- **Updates on Windows.** On first launch you can choose whether Arietta checks for new
  releases. You can change your answer in Settings.
- **About.** Report a problem by email if you have no GitHub account, and "Support it" leads to
  Arietta's page on Liberapay.
- **Exclusive mode on Windows.** Some USB interfaces whose outputs are only numbered refused
  every format; they can now play in exclusive mode. Arietta asks for each format in every usual
  form, and the report about an output lists what was asked for and what the device answered.
- **Fixed:** an update on Windows took the desktop shortcut away unless it was ticked again; it
  now stays. The mark is lit where a bit-perfect stream only goes to the right outputs of a
  device with more channels. Playback stalled when PipeWire moved a stream to an output with
  another number of channels (seen on Ubuntu 26.04). A restored backup could send the listens
  still waiting in the original profile to whatever account was connected next; it no longer
  keeps them, and disconnecting an account always lets go of its waiting listens.

## 0.5.0 (2026-12-19)

- **Library backup and restore** (not fully tested yet). Save your library and portable
  settings, inspect a backup and restore it into a fresh profile. Keep a separate copy
  of your music files. The backup does not include them.

- **Moved or missing music** (not fully tested yet). Under Settings, Library, see
  missing folders, unreadable files and albums without a picture. If a folder moved,
  check what matches at its new location before updating the library. Arietta also
  checks file contents to help recognise renamed tracks.

- **Missing pictures.** Under Settings, Library, choose “Fetch all missing pictures”
  to look for covers in one go. Arietta saves close matches in the library. You can
  stop at any time.

- **Disc audio** (not fully tested yet). Scan again to find chapters in some
  unencrypted DVD-Audio and DVD-Video ISO files and albums in Blu-ray folders
  with one clip per track. DVD chapters play as decoded PCM. DVD-Audio with LPCM
  needs FFmpeg 9 or later.

- **Finding your way around.** Follow artist and album names, go back to the row or
  folder you left, open an album's booklet and look up a missing cover from its album page.
  Sort albums by track count or kind. Now Playing has a focused view with fewer controls.

- **Settings.** Search and tabs stay in reach as you scroll. Jump straight to a
  section or turn on Explanations for more detail.

- **Sound presets** (not fully tested yet). Keep different settings for headphones
  and speakers on the same output, including ReplayGain mode and target level.
  See what a preset will change before choosing it.

- **Loudness measurement.** Unfinished measurements resume when Arietta reopens,
  even with ReplayGain off. Choose Stop measuring to cancel.

- **Mix stereo to mono** (not fully tested yet). Under Settings, Sound, hear both
  channels in either ear. The choice stays with the output when you switch presets.
  Mixing DSD requires conversion to PCM.

- **Safer library upgrades.** If the rollback copy cannot be completed, the upgrade
  stops and the previous copy stays in place. Free some space and try again.

- **Searching during a scan.** You can keep typing while Arietta searches a large
  library. Late results from a previous search are discarded.

- **Scan progress.** While Arietta scans your library, every page shows what it is
  doing and how far it has got.

- **Go on where you left off.** Home's "Go on" starts with the song Arietta was closed on,
  at the place you left it, before long tracks left in the middle.

- **Listening history.** Under Listening, click a song under “Lately” to play it again.
  Its menu adds it to the queue or opens its album.

- **Clearing a search.** Search and filter boxes have an × to empty them. Escape does
  the same.

- **Receivers found as network players more reliably.** A receiver that Arietta finds by
  AirPlay is also asked directly whether it is a network player, so it is listed as one even
  where a firewall drops the answers to Arietta's search.

- **The volume in the signal path.** With Arietta's volume turned down, Now Playing names it
  as a change Arietta makes, not only in the device's line.

- **Songs start whole over HDMI.** Choosing another song while one plays to a receiver
  over HDMI no longer loses the beginning of the new song, also where it has another format
  (a FLAC after DSD or Dolby TrueHD). The silence Arietta sends to keep the receiver's signal is
  now a signal far below hearing (−138 dB) rather than digital zero, which some receivers mute on.

- **Gapless AAC.** On systems with older FFmpeg versions, Arietta now skips the extra
  padding at the end of local MP4 tracks when the file gives the exact sample count.

- **Playback events.** The output report now shows the last 200 events across outputs.
  Filter them by rate, processing stage or interruption, and copy or save the results as text.
  You can also save the full report.

- **Album dynamics during resampling.** When adjacent tracks share an album and its peak
  is known, Arietta leaves the same room for peaks across those tracks, including quiet ones.
  This applies when playing at their original relative levels.

- **Resampling filters.** The new filters target 220 dB of stopband attenuation, up from 180 dB.

- **Quieter DSD128 from PCM.** The look-ahead modulator moves more noise above the audio band.

- **A profile for your headphones by their name** (not fully tested yet): Settings, Sound, looks
  your headphones up in the AutoEq project's list and keeps the profile you choose among your
  equaliser's profiles. Your words are searched on your computer; only the profile chosen is
  fetched. The curve of the profile in use is shown under your profiles, with your other
  profiles for the same headphones faintly behind it.

- **DSD stays DSD** (not fully tested yet): Settings, Output, "DSD that is changed". Where DSD
  has to be changed on its way (the volume turned down, the equaliser, crossfeed, the correction
  filter, levelling), Arietta can make it into DSD again at its own rate after the change, so the
  DAC stays in DSD. The volume is then heard as late as what is queued, about two seconds.

- **"Everything as DSD" keeps the level of DSD:** DSD that went through the equaliser and was made
  into DSD again came out 6 dB quieter than the file's own; it is as loud now.

- **DSD turned down by the DAC's own volume control** (not fully tested yet): for a direct output
  whose DAC has a volume control of its own, Arietta's volume can turn that down while DSD plays,
  and put it back afterwards; the DSD stays the file's own. Some DACs apply their own volume to PCM
  only: try it with the volume low first.

- **The title bar in Arietta's colours** (not fully tested yet): on Windows 11 and KDE Plasma
  the window's title bar and edge take the colours of the look in use, dark or light; on
  Windows 10 the bar is dark or light with it.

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
