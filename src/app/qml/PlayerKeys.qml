// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The player's keys, the same in the full window (Main.qml) and in the mini player
// (MiniPlayer.qml): a Shortcut works in the window its item is in. Settings ("Keys", under
// General) and the README list them; keep the three the same.
Item {
    id: keys
    // Something is being typed into, where a space is a space.
    property bool typing: false
    // Ctrl+M: the mini player in place of the full window, or back.
    signal miniAsked()
    // Ctrl+Q: Arietta is to quit (the full window asks first where there is something to lose).
    signal quitAsked()

    Shortcut { sequences: [StandardKey.Quit, "Ctrl+Q"]; onActivated: keys.quitAsked() }   // (Windows has no standard key for it)
    Shortcut { sequence: "Space"; enabled: !keys.typing; onActivated: playback.togglePause() }
    Shortcut { sequence: "Ctrl+Right"; onActivated: playback.next() }
    Shortcut { sequence: "Ctrl+Left"; onActivated: playback.previous() }
    Shortcut { sequence: "Ctrl+M"; onActivated: keys.miniAsked() }
    // The volume in steps of 3 dB over the slider's range (down to -60 dB, below that silent),
    // and jumps of ten seconds (not in a station). A field being typed in keeps Shift+arrows
    // for itself (it claims them before shortcuts are looked at).
    // As other players have them (Ctrl+S, Ctrl+R and Ctrl+Shift+Down as in Spotify's). Ratings
    // with Ctrl and a figure, not Ctrl+Alt: AltGr comes as Ctrl+Alt on Windows, and with a
    // figure it types brackets on German keyboards.
    Shortcut { sequence: "Ctrl+S"; onActivated: playback.cycleShuffle(true) }
    Shortcut { sequence: "Ctrl+R"; onActivated: playback.cycleRepeat(true) }
    Shortcut { sequence: "Ctrl+Shift+Down"; onActivated: playback.toggleMute() }
    // Slower, faster, and as recorded and back (VLC's and mpv's keys; a text field takes them as letters first).
    Shortcut { sequence: "["; enabled: playback.speedPossible; onActivated: playback.stepSpeed(-1, true) }
    Shortcut { sequence: "]"; enabled: playback.speedPossible; onActivated: playback.stepSpeed(1, true) }
    Shortcut { sequence: "="; enabled: playback.speedPossible; onActivated: playback.toggleSpeed(true) }
    Shortcut { sequence: "Ctrl+0"; onActivated: playback.rateWhatPlays(0) }
    Shortcut { sequence: "Ctrl+1"; onActivated: playback.rateWhatPlays(1) }
    Shortcut { sequence: "Ctrl+2"; onActivated: playback.rateWhatPlays(2) }
    Shortcut { sequence: "Ctrl+3"; onActivated: playback.rateWhatPlays(3) }
    Shortcut { sequence: "Ctrl+4"; onActivated: playback.rateWhatPlays(4) }
    Shortcut { sequence: "Ctrl+5"; onActivated: playback.rateWhatPlays(5) }
    Shortcut { sequence: "Ctrl+Up"; onActivated: playback.stepVolume(1) }
    Shortcut { sequence: "Ctrl+Down"; onActivated: playback.stepVolume(-1) }
    Shortcut { sequence: "Shift+Right"; enabled: playback.duration > 0 && !playback.live; onActivated: playback.seek(Math.min(playback.duration, playback.position + 10)) }
    Shortcut { sequence: "Shift+Left"; enabled: playback.duration > 0 && !playback.live; onActivated: playback.seek(Math.max(0, playback.position - 10)) }
}
