// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

Item {
    signal albumOpened(var albumId)
    readonly property string heading: library.artistName

    AlbumGrid {
        anchors.fill: parent
        anchors.margins: 8
        model: library.artistAlbums
        actions: true
        onOpened: albumId => albumOpened(albumId)
        onPlayed: albumId => playback.playAlbum(albumId)
        onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        onAllPlayed: how => playback.playAlbums("artist", how)
    }
}
